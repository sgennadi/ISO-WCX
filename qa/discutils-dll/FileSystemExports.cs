// ABI v2: read-only filesystems on an explicitly selected partition.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using DiscUtils;
using DiscUtils.Fat;
using DiscUtils.Ntfs;

internal static unsafe partial class Exports
{
    private const int NotFound = 6, BufferSmall = 7, Busy = 8;
    private const int MaxListChars = 1024 * 1024;

    private static string? GuestPath(ushort* path, uint chars, bool rootAllowed)
    {
        if (chars == 0) return rootAllowed ? string.Empty : null;
        if (path == null || chars > 32767) return null;
        string name = new((char*)path, 0, (int)chars);
        if (name.IndexOfAny(['\0', ':', '/', '*', '?']) >= 0 ||
            name.StartsWith('\\') || name.EndsWith('\\') ||
            name.Split('\\').Any(x => x.Length == 0 || x == "." || x == ".."))
            return null;
        return name;
    }

    [UnmanagedCallersOnly(EntryPoint = "du_partition_count", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int PartitionCount(ulong handle, uint* count)
    {
        if (count == null) return Invalid;
        *count = 0;
        try {
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                var table = entry.Disk.Partitions;
                if (table == null) return Unsupported;
                *count = (uint)table.Partitions.Count;
                return Ok;
            }
        } catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_fs_mount", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Mount(ulong handle, uint partition, uint kind)
    {
        if (kind != 1 && kind != 2) return Invalid;
        try {
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                if (entry.Fs != null) return Busy;
                var table = entry.Disk.Partitions;
                if (table == null || partition >= table.Partitions.Count) return Range;
                // No host mount, and the underlying file is opened FileAccess.Read.
                Stream? volume = null;
                DiscFileSystem? fs = null;
                try {
                    Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
                    volume = table.Partitions[(int)partition].Open();
                    if (volume.CanWrite) return Unsupported;
                    if (kind == 1) {
                        if (!NtfsFileSystem.Detect(volume)) return Unsupported;
                        volume.Position = 0;
                        fs = new NtfsFileSystem(volume);
                    } else {
                        if (!FatFileSystem.Detect(volume)) return Unsupported;
                        volume.Position = 0;
                        fs = new FatFileSystem(volume);
                    }
                    entry.Volume = volume; entry.Fs = fs;
                    volume = null; fs = null;
                    return Ok;
                } finally {
                    try { fs?.Dispose(); } finally { volume?.Dispose(); }
                }
            }
        } catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_fs_unmount", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Unmount(ulong handle)
    {
        try {
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                if (entry.Fs == null) return NotFound;
                entry.Unmount();
                return Ok;
            }
        } catch (Exception) { return Io; }
    }

    // Result is a sequence of NUL-terminated UTF-16 basenames; no trailing extra NUL.
    // Supply null + zero capacity to query required code units. No partial output.
    [UnmanagedCallersOnly(EntryPoint = "du_fs_list", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int List(ulong handle, ushort* path, uint chars, uint directories,
        ushort* buffer, uint capacity, uint* required)
    {
        if (required == null) return Invalid;
        *required = 0;
        if (directories > 1 || (buffer == null && capacity != 0)) return Invalid;
        try {
            string? dir = GuestPath(path, chars, true);
            if (dir == null) return Invalid;
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                var fs = entry.Fs;
                if (fs == null) return NotFound;
                if (!fs.DirectoryExists(dir)) return NotFound;
                var names = (directories == 1 ? fs.GetDirectories(dir) : fs.GetFiles(dir))
                    .Select(x => x[(x.LastIndexOf('\\') + 1)..])
                    .OrderBy(x => x, StringComparer.Ordinal).ToArray();
                int need = 0;
                foreach (string name in names) {
                    if (name.Length == 0 || name.Contains('\0') || name.Length >= MaxListChars - need)
                        return Range;
                    need += name.Length + 1;
                }
                *required = (uint)need;
                if (capacity < need) return BufferSmall;
                int pos = 0;
                foreach (string name in names) {
                    name.AsSpan().CopyTo(new Span<char>((char*)buffer + pos, name.Length));
                    pos += name.Length;
                    buffer[pos++] = 0;
                }
                return Ok;
            }
        } catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_fs_file_size", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int FileSize(ulong handle, ushort* path, uint chars, ulong* size)
    {
        if (size == null) return Invalid;
        *size = 0;
        try {
            string? name = GuestPath(path, chars, false);
            if (name == null) return Invalid;
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                var fs = entry.Fs;
                if (fs == null || !fs.FileExists(name)) return NotFound;
                *size = (ulong)fs.GetFileLength(name);
                return Ok;
            }
        } catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_fs_file_read", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int FileRead(ulong handle, ushort* path, uint chars, ulong offset,
        byte* buffer, uint count)
    {
        if (count > MaxRead || (count != 0 && buffer == null)) return Invalid;
        try {
            string? name = GuestPath(path, chars, false);
            if (name == null) return Invalid;
            lock (Gate) {
                if (!Sessions.TryGetValue(handle, out var entry)) return UnknownHandle;
                var fs = entry.Fs;
                if (fs == null || !fs.FileExists(name)) return NotFound;
                using var file = fs.OpenFile(name, FileMode.Open, FileAccess.Read);
                ulong length = (ulong)file.Length;
                if (offset > length || count > length - offset) return Range;
                if (count == 0) return Ok;
                file.Position = (long)offset;
                file.ReadExactly(new Span<byte>(buffer, (int)count));
                return Ok;
            }
        } catch (Exception) { return Io; }
    }
}
