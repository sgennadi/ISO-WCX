// Experimental native C ABI. Read-only single-file virtual disks; no automatic parent lookup.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using DiscUtils;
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
    private sealed class Entry(FileStream file, IDisposable? image, VirtualDisk disk) : IDisposable
    {
        internal VirtualDisk Disk { get; } = disk;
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
            finally { try { Disk.Dispose(); } finally { try { image?.Dispose(); } finally { file.Dispose(); } } }
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_abi_version", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint AbiVersion() => 7;

    [UnmanagedCallersOnly(EntryPoint = "du_open_read", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Open(ushort* path, uint chars, ulong* handle)
    {
        if (handle == null) return Invalid;
        *handle = 0;
        if (path == null || chars == 0 || chars > 32767) return Invalid;
        FileStream? file = null;
        IDisposable? image = null;
        VirtualDisk? disk = null;
        try
        {
            string name = new((char*)path, 0, (int)chars);
            // Refuse device-style paths, relative paths, directories and alternate data streams.
            if (name.Contains('\0') || !Path.IsPathFullyQualified(name) ||
                name.StartsWith(@"\\.\", StringComparison.Ordinal) ||
                name.StartsWith(@"\\?\", StringComparison.Ordinal) ||
                name.AsSpan(2).Contains(':'))
                return Invalid;
            string extension = Path.GetExtension(name).ToLowerInvariant();
            if (extension is not (".vhdx" or ".vhd" or ".vdi" or ".vmdk")) return Invalid;
            file = new FileStream(name, FileMode.Open, FileAccess.Read, FileShare.Read);
            switch (extension)
            {
                case ".vhdx":
                    var vhdx = new VImage(file, Ownership.None);
                    image = vhdx;
                    if (vhdx.NeedsParent) return Unsupported;
                    disk = new VDisk(new[] { vhdx }, Ownership.None);
                    break;
                case ".vhd":
                    var vhd = new DiscUtils.Vhd.DiskImageFile(file, Ownership.None);
                    image = vhd;
                    if (vhd.NeedsParent) return Unsupported;
                    disk = new DiscUtils.Vhd.Disk(new[] { vhd }, Ownership.None);
                    break;
                case ".vdi":
                    var vdi = new DiscUtils.Vdi.DiskImageFile(file, Ownership.None);
                    image = vdi;
                    if (vdi.NeedsParent) return Unsupported;
                    disk = new DiscUtils.Vdi.Disk(vdi);
                    image = null; // the VDI disk owns this layer
                    break;
                case ".vmdk":
                    // Only a binary embedded-descriptor stream, never a text
                    // descriptor that can name external extents.
                    Span<byte> magic = stackalloc byte[4];
                    file.ReadExactly(magic);
                    if (!magic.SequenceEqual("KDMV"u8)) return Unsupported;
                    file.Position = 0;
                    try { disk = new DiscUtils.Vmdk.Disk(file, Ownership.None); }
                    catch (ArgumentException) { return Unsupported; }
                    break;
            }
            if (disk == null) return Unsupported;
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


    [StructLayout(LayoutKind.Sequential)]
    public struct PartitionRange
    {
        public ulong Offset, Length;
    }

    private static bool TryPartitionRange(VirtualDisk disk,
        DiscUtils.Partitions.PartitionInfo p, out PartitionRange range)
    {
        range = default;
        if (p.FirstSector < 0 || p.SectorCount <= 0) return false;
        ulong sector = (ulong)disk.BlockSize;
        ulong capacity = (ulong)disk.Content.Length;
        if (sector != 512 && sector != 4096) return false;
        ulong start = checked((ulong)p.FirstSector * sector);
        ulong bytes = checked((ulong)p.SectorCount * sector);
        if (start > capacity || bytes > capacity - start) return false;
        using var volume = p.Open();
        if (volume.Length < 0 || (ulong)volume.Length != bytes) return false;
        range = new PartitionRange { Offset = start, Length = bytes };
        return true;
    }

    private sealed class PartitionProof(ulong capacity, uint sector, PartitionRange[] ranges, uint selected)
    {
        internal bool Resolve(VirtualDisk disk, out uint index)
        {
            index = uint.MaxValue;
            if ((sector != 512 && sector != 4096) || capacity == 0 ||
                capacity % sector != 0 || disk.BlockSize != sector ||
                (ulong)disk.Content.Length != capacity || selected >= ranges.Length)
                return false;
            var table = disk.Partitions;
            if (table == null) return false;
            var partitions = table.Partitions;
            if (partitions.Count != ranges.Length) return false;

            // Reject invalid, duplicate and overlapping caller ranges before
            // matching the entire set. Each DLL range must map exactly once.
            var sorted = ranges.OrderBy(x => x.Offset).ToArray();
            ulong end = 0;
            foreach (var r in sorted) {
                if (r.Offset < end || r.Offset % sector != 0 || r.Length == 0 ||
                    r.Length % sector != 0 || r.Offset > capacity ||
                    r.Length > capacity - r.Offset) return false;
                end = r.Offset + r.Length;
            }
            var expected = new HashSet<(ulong, ulong)>(ranges.Select(r => (r.Offset, r.Length)));
            var target = ranges[(int)selected];
            for (int i = 0; i < partitions.Count; ++i) {
                if (!TryPartitionRange(disk, partitions[i], out var actual) ||
                    !expected.Remove((actual.Offset, actual.Length))) return false;
                if (actual.Offset == target.Offset && actual.Length == target.Length)
                    index = (uint)i;
            }
            return expected.Count == 0 && index != uint.MaxValue;
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_partition_geometry", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int PartitionGeometry(ulong handle, uint index, ulong* offset, ulong* length)
    {
        if (offset != null) *offset = 0;
        if (length != null) *length = 0;
        if (offset == null || length == null || offset == length) return Invalid;
        try
        {
            lock (Gate)
            {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                var table = entry.Disk.Partitions;
                if (table == null) return Unsupported;
                var partitions = table.Partitions;
                if (index >= partitions.Count) return Range;
                if (!TryPartitionRange(entry.Disk, partitions[(int)index], out var range))
                    return Unsupported;
                *offset = range.Offset;
                *length = range.Length;
                return Ok;
            }
        }
        catch (OverflowException) { return Range; }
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
