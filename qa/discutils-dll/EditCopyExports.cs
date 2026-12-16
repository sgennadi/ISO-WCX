// ABI v3 experimental writer. Never opens the original image for writing.
// All mutations are applied to a separate copy, reopened and checked before
// a no-overwrite rename to the caller's requested new destination.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using DiscUtils;
using DiscUtils.Fat;
using DiscUtils.Ntfs;
using DiscUtils.Streams;
using VImage = DiscUtils.Vhdx.DiskImageFile;
using VDisk = DiscUtils.Vhdx.Disk;

internal static unsafe partial class Exports
{
    private static string? HostVhdxPath(ushort* path, uint chars)
    {
        if (path == null || chars == 0 || chars > 32767) return null;
        string name = new((char*)path, 0, (int)chars);
        if (name.Contains('\0') || !Path.IsPathFullyQualified(name) ||
            name.StartsWith(@"\\.\", StringComparison.Ordinal) ||
            name.StartsWith(@"\\?\", StringComparison.Ordinal) ||
            name.AsSpan(2).Contains(':') ||
            !Path.GetExtension(name).Equals(".vhdx", StringComparison.OrdinalIgnoreCase))
            return null;
        return Path.GetFullPath(name);
    }

    private static DiscFileSystem? OpenFs(Stream volume, uint kind)
    {
        volume.Position = 0;
        if (kind == 1 && NtfsFileSystem.Detect(volume)) {
            volume.Position = 0;
            return new NtfsFileSystem(volume);
        }
        if (kind == 2 && FatFileSystem.Detect(volume)) {
            volume.Position = 0;
            return new FatFileSystem(volume);
        }
        return null;
    }

    private static bool OrdinaryPath(DiscFileSystem fs, string path)
    {
        string prefix = "";
        string[] components = path.Split('\\');
        for (int i = 0; i < components.Length; ++i) {
            string component = components[i];
            if (component.EndsWith('.') || component.EndsWith(' ') ||
                component.IndexOfAny(['<', '>', '"', '|']) >= 0 ||
                component.Any(c => char.IsControl(c))) return false;
            prefix = i == 0 ? component : prefix + "\\" + component;
            bool exists = fs.FileExists(prefix) || fs.DirectoryExists(prefix);
            if (i < components.Length - 1 && !fs.DirectoryExists(prefix)) return false;
            if (exists && (fs.GetAttributes(prefix) & FileAttributes.ReparsePoint) != 0)
                return false;
        }
        return true;
    }

    private static int ApplyEdit(DiscFileSystem fs, string path, uint op, ReadOnlySpan<byte> bytes)
    {
        if (!OrdinaryPath(fs, path)) return Unsupported;
        bool file = fs.FileExists(path), dir = fs.DirectoryExists(path);
        switch (op) {
            case 1: // Add new or replace existing ordinary file.
                if (dir) return Invalid;
                using (var stream = fs.OpenFile(path,
                    file ? FileMode.Truncate : FileMode.CreateNew, FileAccess.Write)) {
                    stream.Write(bytes);
                    stream.Flush();
                }
                return Ok;
            case 2: // Create one directory with an existing parent.
                if (file || dir) return Invalid;
                fs.CreateDirectory(path);
                return Ok;
            case 3: // Delete file only (never a recursive directory deletion).
                if (!file || dir) return NotFound;
                fs.DeleteFile(path);
                return Ok;
            case 4: // Delete an empty directory only.
                if (!dir || file) return NotFound;
                if (fs.GetFiles(path).Any() || fs.GetDirectories(path).Any()) return Unsupported;
                fs.DeleteDirectory(path);
                return Ok;
            default: return Invalid;
        }
    }

    private static bool VerifyEdit(DiscFileSystem fs, string path, uint op, ReadOnlySpan<byte> bytes)
    {
        if (op == 2) return fs.DirectoryExists(path);
        if (op == 3 || op == 4) return !fs.FileExists(path) && !fs.DirectoryExists(path);
        if (!fs.FileExists(path) || fs.GetFileLength(path) != bytes.Length) return false;
        using var stream = fs.OpenFile(path, FileMode.Open, FileAccess.Read);
        byte[] buffer = new byte[Math.Min(1024 * 1024, bytes.Length)];
        int pos = 0;
        while (pos < bytes.Length) {
            int n = Math.Min(buffer.Length, bytes.Length - pos);
            stream.ReadExactly(buffer.AsSpan(0, n));
            if (!buffer.AsSpan(0, n).SequenceEqual(bytes.Slice(pos, n))) return false;
            pos += n;
        }
        return stream.ReadByte() == -1;
    }

    [UnmanagedCallersOnly(EntryPoint = "du_edit_copy", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int EditCopy(ushort* source, uint sourceChars, ushort* destination, uint destinationChars,
        uint partition, uint kind, uint operation, ushort* path, uint chars, byte* data, uint count)
    {
        if (kind is not (1 or 2) || operation < 1 || operation > 4 ||
            count > MaxRead || (count != 0 && data == null) || (operation != 1 && count != 0))
            return Invalid;
        string? temp = null;
        bool ownsTemp = false;
        try {
            string? input = HostVhdxPath(source, sourceChars);
            string? output = HostVhdxPath(destination, destinationChars);
            string? name = GuestPath(path, chars, false);
            if (input == null || output == null || name == null ||
                StringComparer.OrdinalIgnoreCase.Equals(input, output) ||
                File.Exists(output) || Directory.Exists(output)) return Invalid;
            string? folder = Path.GetDirectoryName(output);
            if (folder == null || !Directory.Exists(folder)) return Invalid;
            var bytes = new ReadOnlySpan<byte>(data, (int)count);
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            // Deny competing writers for the entire transaction.
            using var original = new FileStream(input, FileMode.Open, FileAccess.Read, FileShare.Read);
            using (var image = new VImage(original, Ownership.None)) {
                if (image.NeedsParent) return Unsupported;
            }
            original.Position = 0;
            temp = Path.Combine(folder, ".du-edit-" + Guid.NewGuid().ToString("N") + ".tmp");
            using (var staged = new FileStream(temp, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None)) {
                ownsTemp = true;
                original.CopyTo(staged, 1024 * 1024);
                staged.Flush(true);
                staged.Position = 0;
                using (var layer = new VImage(staged, Ownership.None))
                using (var disk = new VDisk(new[] { layer }, Ownership.None)) {
                    if (layer.NeedsParent) return Unsupported;
                    var table = disk.Partitions;
                    if (table == null || partition >= table.Partitions.Count) return Range;
                    using var volume = table.Partitions[(int)partition].Open();
                    if (!volume.CanWrite) return Unsupported;
                    using var fs = OpenFs(volume, kind);
                    if (fs == null || !fs.CanWrite) return Unsupported;
                    int status = ApplyEdit(fs, name, operation, bytes);
                    if (status != Ok) return status;
                }
                staged.Flush(true);
                staged.Position = 0;
                // Independent reopen of the updated disk and filesystem object.
                using (var layer = new VImage(staged, Ownership.None))
                using (var disk = new VDisk(new[] { layer }, Ownership.None)) {
                    var table = disk.Partitions;
                    if (table == null || partition >= table.Partitions.Count) return Io;
                    using var volume = table.Partitions[(int)partition].Open();
                    using var fs = OpenFs(volume, kind);
                    if (fs == null || !VerifyEdit(fs, name, operation, bytes)) return Io;
                }
                staged.Flush(true);
            }
            // No overwrite, even if a competing process created the destination.
            File.Move(temp, output, overwrite: false);
            ownsTemp = false;
            return Ok;
        } catch (Exception) { return Io; }
        finally {
            if (ownsTemp && temp != null) {
                try { File.Delete(temp); } catch (Exception) { }
            }
        }
    }
}
