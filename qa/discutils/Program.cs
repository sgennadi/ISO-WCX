// Test-only independent DiscUtils oracle. Never loaded by ISO-WCX.
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using DiscUtils;
using DiscUtils.Fat;
using DiscUtils.Ntfs;
using DiscUtils.Partitions;
using DiscUtils.Streams;

internal static partial class Program
{
    private const int MiB = 1024 * 1024;
    private const long Capacity = 64L * MiB;
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new InvalidDataException(message);
    }

    private static VirtualDisk Open(string path, FileAccess access) =>
        Path.GetExtension(path).ToLowerInvariant() switch
        {
            ".vhd" => new DiscUtils.Vhd.Disk(path, access),
            ".vhdx" => new DiscUtils.Vhdx.Disk(path, access),
            ".vdi" => new DiscUtils.Vdi.Disk(path, access),
            ".vmdk" => new DiscUtils.Vmdk.Disk(path, access),
            _ => throw new ArgumentException("Unsupported test disk extension")
        };

    private static void Create(string path, string layout, long size, Action<VirtualDisk> work)
    {
        Require(!File.Exists(path), "Refusing to overwrite a fixture");
        Require(size > 0 && size % 512 == 0, "Invalid logical capacity");
        Require(layout == "dynamic" || layout == "fixed", "Invalid layout");
        bool fixedDisk = layout == "fixed";
        if (Path.GetExtension(path).Equals(".vmdk", StringComparison.OrdinalIgnoreCase))
        {
            Require(!fixedDisk, "VMDK test supports monolithic sparse only");
            using var disk = DiscUtils.Vmdk.Disk.Initialize(path, size,
                DiscUtils.Vmdk.DiskCreateType.MonolithicSparse);
            work(disk);
            return;
        }
        using var stream = new FileStream(path, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None);
        using VirtualDisk image = Path.GetExtension(path).ToLowerInvariant() switch
        {
            ".vhd" => fixedDisk
                ? DiscUtils.Vhd.Disk.InitializeFixed(stream, Ownership.None, size)
                : DiscUtils.Vhd.Disk.InitializeDynamic(stream, Ownership.None, size),
            ".vhdx" => fixedDisk
                ? DiscUtils.Vhdx.Disk.InitializeFixed(stream, Ownership.None, size)
                : DiscUtils.Vhdx.Disk.InitializeDynamic(stream, Ownership.None, size),
            ".vdi" => fixedDisk
                ? DiscUtils.Vdi.Disk.InitializeFixed(stream, Ownership.None, size)
                : DiscUtils.Vdi.Disk.InitializeDynamic(stream, Ownership.None, size),
            _ => throw new ArgumentException("Unsupported test disk extension")
        };
        work(image);
    }

    private static void ImportRaw(string raw, string image, string layout)
    {
        using var source = File.OpenRead(raw);
        var sw = Stopwatch.StartNew();
        Create(image, layout, source.Length, disk =>
        {
            Require(disk.Content.Length == source.Length, "Created capacity mismatch");
            byte[] buffer = new byte[MiB];
            while (source.Position < source.Length)
            {
                long offset = source.Position;
                int count = (int)Math.Min(buffer.Length, source.Length - offset);
                source.ReadExactly(buffer.AsSpan(0, count));
                // Preserve zero holes in dynamic fixtures.
                if (buffer.AsSpan(0, count).IndexOfAnyExcept((byte)0) < 0) continue;
                disk.Content.Position = offset;
                disk.Content.Write(buffer, 0, count);
            }
            disk.Content.Flush();
        });
        Console.WriteLine($"create {Path.GetFileName(image)} {source.Length} logical bytes {new FileInfo(image).Length} physical bytes {sw.Elapsed.TotalMilliseconds:F1} ms");
    }

    private static string Hash(Stream stream)
    {
        stream.Position = 0;
        return Convert.ToHexString(SHA256.HashData(stream));
    }

    private static void Check(string image, string raw)
    {
        using var reference = File.OpenRead(raw);
        string expected = Hash(reference);
        var sw = Stopwatch.StartNew();
        using var disk = Open(image, FileAccess.Read);
        Require(disk.Content.Length == reference.Length, "Logical capacity mismatch");
        string actual = Hash(disk.Content);
        Require(expected == actual, "Whole logical SHA256 mismatch");
        double elapsed = sw.Elapsed.TotalSeconds;
        Console.WriteLine($"check {Path.GetFileName(image)} sha256={actual} {elapsed * 1000:F1} ms {reference.Length / (double)MiB / Math.Max(elapsed, 0.000001):F1} logical MiB/s");
    }

    private static void ExtractFat(string image, string path)
    {
        using var disk = Open(image, FileAccess.Read);
        var table = disk.Partitions ?? throw new InvalidDataException("Missing partition table");
        Require(table.Partitions.Count == 1, "Expected one partition");
        using var volume = table.Partitions[0].Open();
        using var fs = new FatFileSystem(volume);
        using var input = fs.OpenFile(path.Replace('/', '\\'), FileMode.Open, FileAccess.Read);
        input.CopyTo(Console.OpenStandardOutput());
    }

    private static void EditSectors(string image, string raw)
    {
        // Only generated fixtures, not production disks. Test an unaligned
        // write across a 2-MiB boundary and a write in an untouched hole.
        using var expected = new FileStream(raw, FileMode.Open, FileAccess.ReadWrite, FileShare.None);
        using var disk = Open(image, FileAccess.ReadWrite);
        Require(disk.Content.Length == expected.Length, "Capacity before write");
        byte[] patch = new byte[8192];
        new Random(1729).NextBytes(patch);
        foreach (long offset in new[] { 2L * MiB - 137, 48L * MiB + 7 })
        {
            expected.Position = offset;
            expected.Write(patch);
            disk.Content.Position = offset;
            disk.Content.Write(patch);
        }
        disk.Content.Flush();
    }

    // Test-only generated 5-GiB dynamic VHDX fixture, with 64-bit offsets.
    private static void PatchLargeVhdx(string image)
    {
        const long GiB = 1024L * MiB;
        Require(Path.GetExtension(image).Equals(".vhdx", StringComparison.OrdinalIgnoreCase),
            "Expected large VHDX fixture");
        using var disk = Open(image, FileAccess.ReadWrite);
        Require(disk.Content.Length == 5 * GiB, "Large fixture capacity mismatch");
        foreach (var (offset, count, value) in new (long, int, byte)[]
        {
            (4 * GiB - 137, 8192, 0xa5),
            (4 * GiB + 256L * MiB + 7, 4096, 0x5a)
        })
        {
            Require(offset >= 0 && count <= disk.Content.Length - offset,
                "Large fixture write outside capacity");
            byte[] patch = new byte[count];
            Array.Fill(patch, value);
            disk.Content.Position = offset;
            disk.Content.Write(patch);
        }
        disk.Content.Flush();
    }

    private static void NtfsRoundTrip(string image, bool gpt)
    {
        const string dir = "Reports";
        const string survivor = @"Reports\KEEP.TXT";
        const string audit = survivor + ":Audit";
        const string file = @"Reports\Unicode-שלום-данные.bin";
        byte[] payload = new byte[MiB + 333];
        new Random(931).NextBytes(payload);
        Create(image, "dynamic", Capacity, disk =>
        {
            PartitionTable table = gpt
                ? GuidPartitionTable.Initialize(disk, WellKnownPartitionType.WindowsNtfs)
                : BiosPartitionTable.Initialize(disk, WellKnownPartitionType.WindowsNtfs);
            var part = table.Partitions[0];
            using var volume = part.Open();
            using var fs = NtfsFileSystem.Format(volume, "WCXTEST",
                disk.Geometry ?? disk.BiosGeometry, part.FirstSector, part.SectorCount);
            fs.CreateDirectory(dir);
            using var output = fs.OpenFile(file, FileMode.Create, FileAccess.Write);
            output.Write(payload);
        });
        using (var disk = Open(image, FileAccess.Read))
        using (var volume = disk.Partitions!.Partitions[0].Open())
        using (var fs = new NtfsFileSystem(volume))
        using (var input = fs.OpenFile(file, FileMode.Open, FileAccess.Read))
        {
            Require((disk.Partitions is GuidPartitionTable) == gpt, "Partition scheme mismatch");
            Require(input.Length == payload.Length && Hash(input) == Convert.ToHexString(SHA256.HashData(payload)),
                "NTFS initial readback mismatch");
        }
        byte[] replacement = Encoding.UTF8.GetBytes("Independent NTFS edit: שלום данные");
        using (var disk = Open(image, FileAccess.ReadWrite))
        using (var volume = disk.Partitions!.Partitions[0].Open())
        using (var fs = new NtfsFileSystem(volume))
        using (var output = fs.OpenFile(file, FileMode.Create, FileAccess.Write))
            output.Write(replacement);
        using (var disk = Open(image, FileAccess.ReadWrite))
        using (var volume = disk.Partitions!.Partitions[0].Open())
        using (var fs = new NtfsFileSystem(volume))
        {
            using (var input = fs.OpenFile(file, FileMode.Open, FileAccess.Read))
                Require(input.Length == replacement.Length &&
                    Hash(input) == Convert.ToHexString(SHA256.HashData(replacement)),
                    "NTFS replacement readback mismatch");
            fs.DeleteFile(file);
            using (var marker = fs.OpenFile(survivor, FileMode.Create, FileAccess.Write))
                marker.Write(payload.AsSpan(0, 256));
            using (var ads = fs.OpenFile(audit, FileMode.Create, FileAccess.Write))
                ads.Write("iso-wcx-stream"u8);
            using (var keep = fs.OpenFile(survivor, FileMode.Truncate, FileAccess.Write))
                keep.Write(replacement);
            if (gpt) {
                using var unicode = fs.OpenFile(@"Reports\שלום-данные.txt", FileMode.Create, FileAccess.Write);
                unicode.Write("native DLL Unicode"u8);
            }
        }
        using (var disk = Open(image, FileAccess.Read))
        using (var volume = disk.Partitions!.Partitions[0].Open())
        using (var fs = new NtfsFileSystem(volume))
        {
            Require(!fs.FileExists(file), "NTFS deletion not persistent");
            Require(fs.GetAlternateDataStreams(survivor).Contains("Audit"),
                "NTFS named stream disappeared");
            using (var ads = fs.OpenFile(audit, FileMode.Open, FileAccess.Read))
                Require(Hash(ads) == Convert.ToHexString(SHA256.HashData("iso-wcx-stream"u8)),
                    "NTFS named stream changed after default stream replacement");
            // Reopen the unnamed stream after reading Audit. Check truncation and
            // exact bytes independently of the named stream's hash.
            using var input = fs.OpenFile(survivor, FileMode.Open, FileAccess.Read);
            Require(input.Length == replacement.Length, "NTFS default stream length mismatch");
            byte[] actual = new byte[replacement.Length];
            input.ReadExactly(actual);
            Require(actual.AsSpan().SequenceEqual(replacement), "NTFS surviving file mismatch");
        }
        Console.WriteLine($"PASS NTFS {(gpt ? "GPT" : "MBR")} {Path.GetFileName(image)} Unicode create/replace/delete/reopen, default stream and Audit bytes preserved");
    }

    private static void SelfTest(string root)
    {
        Directory.CreateDirectory(root);
        string original = Path.Combine(root, "original.raw");
        using (var file = new FileStream(original, FileMode.CreateNew, FileAccess.Write))
        {
            file.SetLength(Capacity);
            byte[] data = new byte[MiB];
            new Random(42).NextBytes(data);
            foreach (long offset in new[] { 0L, 2L * MiB, 35L * MiB, Capacity - MiB })
            {
                file.Position = offset;
                file.Write(data);
            }
        }
        foreach (string extension in new[] { "vhd", "vhdx", "vdi", "vmdk" })
        foreach (string layout in extension == "vmdk" ? new[] { "dynamic" } : new[] { "dynamic", "fixed" })
        {
            string key = $"{extension}-{layout}";
            string image = Path.Combine(root, $"{key}.{extension}");
            string expected = Path.Combine(root, $"{key}.raw");
            File.Copy(original, expected);
            ImportRaw(expected, image, layout);
            Check(image, expected);
            EditSectors(image, expected);
            Check(image, expected);
        }
        NtfsRoundTrip(Path.Combine(root, "ntfs-gpt.vhdx"), true);
        NtfsRoundTrip(Path.Combine(root, "ntfs-mbr.vhd"), false);
        Vhdx4Kn(root, false);
        Vhdx4Kn(root, true);
        VhdxChain(root);
        Console.WriteLine($"PASS managed/AOT {System.Runtime.InteropServices.RuntimeInformation.ProcessArchitecture}, peak working set {Process.GetCurrentProcess().PeakWorkingSet64 / MiB} MiB");
    }

    private static void CreateLargeNtfsFixture(string image)
    {
        Create(image, "dynamic", 6L * 1024 * 1024 * 1024, disk =>
        {
            var table = GuidPartitionTable.Initialize(disk, WellKnownPartitionType.WindowsNtfs);
            // Larger GPT disks can receive a separate Microsoft reserved partition.
            var part = table.Partitions.OrderByDescending(x => x.SectorCount).First();
            Require(part.SectorCount * 512L > 5L * 1024 * 1024 * 1024, "NTFS fixture partition too small");
            Console.WriteLine($"Large NTFS partition: {part.SectorCount} sectors, {table.Partitions.Count} partitions");
            using var volume = part.Open();
            using var fs = NtfsFileSystem.Format(volume, "WCXLARGE",
                disk.Geometry ?? disk.BiosGeometry, part.FirstSector, part.SectorCount);
            using var output = fs.OpenFile("KEEP.TXT", FileMode.CreateNew, FileAccess.Write);
            output.Write(Encoding.UTF8.GetBytes("original"));
        });
    }

    private static int Main(string[] args)
    {
        try
        {
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            switch (args)
            {
                case ["large-ntfs-fixture", var image]: CreateLargeNtfsFixture(image); break;
                case ["selftest", var root]: SelfTest(Path.GetFullPath(root)); break;
                case ["create", var raw, var image, var layout]: ImportRaw(raw, image, layout); break;
                case ["check", var image, var raw]: Check(image, raw); break;
                case ["fat-cat", var image, var path]: ExtractFat(image, path); break;
                case ["large-vhdx-patch", var image]: PatchLargeVhdx(image); break;
                default: throw new ArgumentException("selftest ROOT | create RAW IMAGE dynamic/fixed | check IMAGE RAW | fat-cat IMAGE PATH | large-vhdx-patch IMAGE | large-ntfs-fixture IMAGE");
            }
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
