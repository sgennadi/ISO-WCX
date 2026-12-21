// ABI v5 experimental writer. Never opens the original image for writing.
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
    private static string? HostPath(ushort* path, uint chars, bool vhdxOnly)
    {
        if (path == null || chars == 0 || chars > 32767) return null;
        string name = new((char*)path, 0, (int)chars);
        if (name.Contains('\0') || !Path.IsPathFullyQualified(name) ||
            name.StartsWith(@"\\.\", StringComparison.Ordinal) ||
            name.StartsWith(@"\\?\", StringComparison.Ordinal) ||
            name.AsSpan(2).Contains(':') ||
            (vhdxOnly && !Path.GetExtension(name).Equals(".vhdx", StringComparison.OrdinalIgnoreCase)))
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

    private const int Cancelled = 9;
    private const int ChunkSize = 1024 * 1024;
    // Existing single-file callback and richer batch callback share the same engine.
    private readonly struct Progress
    {
        private readonly delegate* unmanaged[Cdecl]<uint, ulong, ulong, nint, int> single;
        private readonly delegate* unmanaged[Cdecl]<uint, uint, uint, ulong, ulong, nint, int> batch;
        private readonly nint context;
        private readonly uint index, count;
        public Progress(delegate* unmanaged[Cdecl]<uint, ulong, ulong, nint, int> cb, nint ctx)
        { single = cb; batch = null; context = ctx; index = uint.MaxValue; count = 1; }
        public Progress(delegate* unmanaged[Cdecl]<uint, uint, uint, ulong, ulong, nint, int> cb,
            nint ctx, uint index, uint count)
        { single = null; batch = cb; context = ctx; this.index = index; this.count = count; }
        public Progress At(uint value) => batch == null ? this : new Progress(batch, context, value, count);
        public void Report(uint phase, long done, long total)
        {
            int stop = batch != null ? batch(phase, index, count, (ulong)done, (ulong)total, context)
                : single != null ? single(phase, (ulong)done, (ulong)total, context) : 0;
            if (stop != 0) throw new OperationCanceledException();
        }
    }

    private sealed record EditSpec(uint Operation, string Path, Stream Payload);

    private static void Transfer(Stream input, Stream output,
        Progress progress, uint phase)
    {
        input.Position = 0;
        long total = input.Length, done = 0;
        byte[] buffer = new byte[ChunkSize];
        progress.Report(phase, 0, total);
        while (done < total) {
            int n = (int)Math.Min(buffer.Length, total - done);
            input.ReadExactly(buffer.AsSpan(0, n));
            output.Write(buffer, 0, n);
            done += n;
            progress.Report(phase, done, total);
        }
        if (input.ReadByte() != -1) throw new IOException("Input length changed");
    }

    // CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 49, METHOD_BUFFERED, FILE_ANY_ACCESS).
    private const uint FsctlSetSparse = 0x000900C4;
    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern int DeviceIoControl(Microsoft.Win32.SafeHandles.SafeFileHandle file,
        uint control, nint input, uint inputSize, nint output, uint outputSize,
        out uint returned, nint overlapped);

    private static void CloneImage(FileStream input, FileStream output, Progress progress)
    {
        // Only a freshly created, empty destination may use skipped zero ranges.
        if (output.Length != 0) throw new IOException("Clone destination not empty");
        if (!OperatingSystem.IsWindows() ||
            DeviceIoControl(output.SafeFileHandle, FsctlSetSparse, 0, 0, 0, 0, out _, 0) == 0) {
            Transfer(input, output, progress, 1);
            return;
        }
        input.Position = 0;
        long total = input.Length, done = 0;
        byte[] buffer = new byte[ChunkSize];
        progress.Report(1, 0, total);
        // Extending a new sparse file creates logical zero-filled holes, including a zero tail.
        output.SetLength(total);
        output.Position = 0;
        while (done < total) {
            int n = (int)Math.Min(buffer.Length, total - done);
            var block = buffer.AsSpan(0, n);
            input.ReadExactly(block);
            if (block.IndexOfAnyExcept((byte)0) >= 0)
                output.Write(block);
            else
                output.Seek(n, SeekOrigin.Current);
            done += n;
            progress.Report(1, done, total);
        }
        if (input.ReadByte() != -1 || output.Position != total || output.Length != total)
            throw new IOException("Clone length mismatch");
    }

    private static int ApplyEdit(DiscFileSystem fs, string path, uint op, Stream payload,
        Progress progress)
    {
        if (!OrdinaryPath(fs, path)) return Unsupported;
        bool file = fs.FileExists(path), dir = fs.DirectoryExists(path);
        switch (op) {
            case 1: // Add new or replace existing ordinary file.
                if (dir) return Invalid;
                using (var stream = fs.OpenFile(path,
                    file ? FileMode.Truncate : FileMode.CreateNew, FileAccess.Write)) {
                    Transfer(payload, stream, progress, 2);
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

    private static bool VerifyEdit(DiscFileSystem fs, string path, uint op, Stream payload,
        Progress progress)
    {
        if (op == 2) return fs.DirectoryExists(path);
        if (op == 3 || op == 4) return !fs.FileExists(path) && !fs.DirectoryExists(path);
        long length = payload.Length;
        if (!fs.FileExists(path) || fs.GetFileLength(path) != length) return false;
        using var stream = fs.OpenFile(path, FileMode.Open, FileAccess.Read);
        payload.Position = 0;
        byte[] expected = new byte[ChunkSize], actual = new byte[ChunkSize];
        long pos = 0;
        progress.Report(3, 0, length);
        while (pos < length) {
            int n = (int)Math.Min(expected.Length, length - pos);
            payload.ReadExactly(expected.AsSpan(0, n));
            stream.ReadExactly(actual.AsSpan(0, n));
            if (!actual.AsSpan(0, n).SequenceEqual(expected.AsSpan(0, n))) return false;
            pos += n;
            progress.Report(3, pos, length);
        }
        return stream.ReadByte() == -1 && payload.ReadByte() == -1;
    }

    [UnmanagedCallersOnly(EntryPoint = "du_edit_copy", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int EditCopy(ushort* source, uint sourceChars, ushort* destination, uint destinationChars,
        uint partition, uint kind, uint operation, ushort* path, uint chars, byte* data, uint count)
    {
        if (kind is not (1 or 2) || operation < 1 || operation > 4 ||
            count > MaxRead || (count != 0 && data == null) || (operation != 1 && count != 0))
            return Invalid;
        try {
            using Stream payload = count == 0 ? new MemoryStream() : new UnmanagedMemoryStream(data, count);
            string? guest = GuestPath(path, chars, false);
            if (guest == null) return Invalid;
            return EditCore(source, sourceChars, destination, destinationChars, partition, kind,
                [new EditSpec(operation, guest, payload)], default, null);
        } catch (Exception) { return Io; }
    }

    [UnmanagedCallersOnly(EntryPoint = "du_edit_copy_file", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int EditCopyFile(ushort* source, uint sourceChars, ushort* destination, uint destinationChars,
        uint partition, uint kind, ushort* path, uint chars, ushort* payloadPath, uint payloadChars,
        delegate* unmanaged[Cdecl]<uint, ulong, ulong, nint, int> cb, nint context)
    {
        if (kind is not (1 or 2)) return Invalid;
        try {
            string? host = HostPath(payloadPath, payloadChars, false);
            if (host == null) return Invalid;
            // Keep the source payload locked against other writers until verification completes.
            using var payload = new FileStream(host, FileMode.Open, FileAccess.Read, FileShare.Read);
            string? guest = GuestPath(path, chars, false);
            if (guest == null) return Invalid;
            return EditCore(source, sourceChars, destination, destinationChars, partition, kind,
                [new EditSpec(1, guest, payload)], new Progress(cb, context), null);
        } catch (Exception) { return Io; }
    }

    private static int EditCore(ushort* source, uint sourceChars, ushort* destination, uint destinationChars,
        uint partition, uint kind, IReadOnlyList<EditSpec> edits, Progress progress, uint* failedIndex, PartitionProof? proof = null)
    {
        string? temp = null;
        bool ownsTemp = false;
        try {
            string? input = HostPath(source, sourceChars, true);
            string? output = HostPath(destination, destinationChars, true);
            if (input == null || output == null ||
                StringComparer.OrdinalIgnoreCase.Equals(input, output) ||
                File.Exists(output) || Directory.Exists(output)) return Invalid;
            string? folder = Path.GetDirectoryName(output);
            if (folder == null || !Directory.Exists(folder)) return Invalid;
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            // Deny competing writers. Share deletion only to permit an outer Win32
            // bridge guard with DELETE access (that guard itself denies other renames).
            // Out-of-place calls still read the original open file handle.
            using var original = new FileStream(input, FileMode.Open, FileAccess.Read,
                FileShare.Read | FileShare.Delete);
            using (var image = new VImage(original, Ownership.None)) {
                if (image.NeedsParent) return Unsupported;
                if (proof != null) {
                    using var disk = new VDisk(new[] { image }, Ownership.None);
                    if (!proof.Resolve(disk, out partition)) return Unsupported;
                }
            }
            original.Position = 0;
            temp = Path.Combine(folder, ".du-edit-" + Guid.NewGuid().ToString("N") + ".tmp");
            using (var staged = new FileStream(temp, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None)) {
                ownsTemp = true;
                CloneImage(original, staged, progress.At(uint.MaxValue));
                staged.Flush(true);
                staged.Position = 0;
                using (var layer = new VImage(staged, Ownership.None))
                using (var disk = new VDisk(new[] { layer }, Ownership.None)) {
                    if (layer.NeedsParent) return Unsupported;
                    if (proof != null && !proof.Resolve(disk, out partition)) return Unsupported;
                    var table = disk.Partitions;
                    if (table == null || partition >= table.Partitions.Count) return Range;
                    using var volume = table.Partitions[(int)partition].Open();
                    if (!volume.CanWrite) return Unsupported;
                    using var fs = OpenFs(volume, kind);
                    if (fs == null || !fs.CanWrite) return Unsupported;
                    for (int i = 0; i < edits.Count; ++i) {
                        if (failedIndex != null) *failedIndex = (uint)i;
                        EditSpec edit = edits[i];
                        Progress item = progress.At((uint)i);
                        if (edit.Operation != 1) item.Report(2, 0, 0);
                        int status = ApplyEdit(fs, edit.Path, edit.Operation, edit.Payload, item);
                        if (status != Ok) return status;
                    }
                    if (failedIndex != null) *failedIndex = uint.MaxValue;
                }
                staged.Flush(true);
                staged.Position = 0;
                // Independent reopen of the updated disk and filesystem object.
                using (var layer = new VImage(staged, Ownership.None))
                using (var disk = new VDisk(new[] { layer }, Ownership.None)) {
                    if (proof != null && !proof.Resolve(disk, out partition)) return Io;
                    var table = disk.Partitions;
                    if (table == null || partition >= table.Partitions.Count) return Io;
                    using var volume = table.Partitions[(int)partition].Open();
                    using var fs = OpenFs(volume, kind);
                    if (fs == null) return Io;
                    for (int i = 0; i < edits.Count; ++i) {
                        if (failedIndex != null) *failedIndex = (uint)i;
                        EditSpec edit = edits[i];
                        Progress item = progress.At((uint)i);
                        if (edit.Operation != 1) item.Report(3, 0, 0);
                        if (!VerifyEdit(fs, edit.Path, edit.Operation, edit.Payload, item)) return Io;
                    }
                    if (failedIndex != null) *failedIndex = uint.MaxValue;
                }
                staged.Flush(true);
            }
            // No overwrite, even if a competing process created the destination.
            File.Move(temp, output, overwrite: false);
            ownsTemp = false;
            return Ok;
        } catch (OperationCanceledException) { return Cancelled; }
        catch (Exception) { return Io; }
        finally {
            if (ownsTemp && temp != null) {
                try { File.Delete(temp); } catch (Exception) { }
            }
        }
    }
}
