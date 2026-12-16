// Experimental native C ABI. Read-only regular VHDX files; no automatic parent lookup.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using DiscUtils.Streams;
using VImage = DiscUtils.Vhdx.DiskImageFile;
using VDisk = DiscUtils.Vhdx.Disk;

internal static unsafe partial class Exports
{
    private const int Ok = 0, Invalid = 1, Io = 2, Unsupported = 3, UnknownHandle = 4, Range = 5;
    private const int MaxRead = 16 * 1024 * 1024;
    private static readonly object Gate = new();
    private static readonly Dictionary<ulong, Entry> Sessions = new();
    private static ulong next;
    private sealed class Entry(FileStream file, VImage image, VDisk disk) : IDisposable
    {
        internal VDisk Disk { get; } = disk;
        internal Stream? Volume;
        internal DiscUtils.DiscFileSystem? Fs;
        internal void Unmount()
        {
            var fs = Fs; var volume = Volume;
            Fs = null; Volume = null;
            try { fs?.Dispose(); } finally { volume?.Dispose(); }
        }
        public void Dispose()
        {
            try { Unmount(); }
            finally { try { Disk.Dispose(); } finally { try { image.Dispose(); } finally { file.Dispose(); } } }
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_abi_version", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint AbiVersion() => 2;

    [UnmanagedCallersOnly(EntryPoint = "du_open_read", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Open(ushort* path, uint chars, ulong* handle)
    {
        if (handle == null) return Invalid;
        *handle = 0;
        if (path == null || chars == 0 || chars > 32767) return Invalid;
        FileStream? file = null;
        VImage? image = null;
        VDisk? disk = null;
        try
        {
            string name = new((char*)path, 0, (int)chars);
            // Refuse device-style paths, relative paths, directories and alternate data streams.
            if (name.Contains('\0') || !Path.IsPathFullyQualified(name) ||
                name.StartsWith(@"\\.\", StringComparison.Ordinal) ||
                name.StartsWith(@"\\?\", StringComparison.Ordinal) ||
                name.AsSpan(2).Contains(':') ||
                !Path.GetExtension(name).Equals(".vhdx", StringComparison.OrdinalIgnoreCase))
                return Invalid;
            file = new FileStream(name, FileMode.Open, FileAccess.Read, FileShare.Read);
            image = new VImage(file, Ownership.None);
            if (image.NeedsParent) return Unsupported;
            disk = new VDisk(new[] { image }, Ownership.None);
            if (disk.Content.Length <= 0 || (disk.BlockSize != 512 && disk.BlockSize != 4096))
                return Unsupported;
            lock (Gate)
            {
                if (next == ulong.MaxValue) return Unsupported;
                ulong id = ++next;
                Sessions.Add(id, new Entry(file, image, disk));
                file = null; image = null; disk = null;
                *handle = id;
            }
            return Ok;
        }
        catch (Exception) { return Io; }
        finally
        {
            // No exceptions may escape the native ABI, including cleanup errors.
            try { disk?.Dispose(); } catch (Exception) { }
            try { image?.Dispose(); } catch (Exception) { }
            try { file?.Dispose(); } catch (Exception) { }
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_geometry", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Geometry(ulong handle, ulong* capacity, uint* sector)
    {
        if (capacity == null || sector == null) return Invalid;
        *capacity = 0; *sector = 0;
        try
        {
            lock (Gate)
            {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                *capacity = (ulong)entry.Disk.Content.Length;
                *sector = (uint)entry.Disk.BlockSize;
                return Ok;
            }
        }
        catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_read", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Read(ulong handle, ulong offset, byte* buffer, uint count)
    {
        if (count > MaxRead || (count != 0 && buffer == null)) return Invalid;
        try
        {
            lock (Gate)
            {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                Stream content = entry.Disk.Content;
                ulong capacity = (ulong)content.Length;
                if (offset > capacity || count > capacity - offset) return Range;
                if (count == 0) return Ok;
                content.Position = (long)offset;
                content.ReadExactly(new Span<byte>(buffer, (int)count));
                return Ok;
            }
        }
        catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_close", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Close(ulong handle)
    {
        try
        {
            lock (Gate)
            {
                if (!Sessions.Remove(handle, out var entry)) return UnknownHandle;
                entry.Dispose();
                return Ok;
            }
        }
        catch (Exception) { return Io; }
    }
}
