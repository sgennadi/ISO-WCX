// Generated test images only. No host mounts or external parent paths.
using DiscUtils;
using DiscUtils.Streams;
using VImage = DiscUtils.Vhdx.DiskImageFile;
using VDisk = DiscUtils.Vhdx.Disk;

internal static partial class Program
{
    private static void Fill(Stream stream, long offset, int length, byte value)
    {
        byte[] bytes = new byte[length];
        Array.Fill(bytes, value);
        stream.Position = offset;
        stream.Write(bytes, 0, length);
    }

    private static string PhysicalHash(string path)
    {
        using var file = File.OpenRead(path);
        return Hash(file);
    }

    private static void Vhdx4Kn(string root, bool fixedSize)
    {
        string mode = fixedSize ? "fixed" : "dynamic";
        string path = Path.Combine(root, $"4kn-{mode}.vhdx");
        const long size = 128L * MiB;
        var geometry = Geometry.FromCapacity(size, 4096);
        using (var file = new FileStream(path, FileMode.CreateNew, FileAccess.ReadWrite))
        using (var disk = fixedSize
            ? VDisk.InitializeFixed(file, Ownership.None, size, geometry)
            : VDisk.InitializeDynamic(file, Ownership.None, size, geometry))
        {
            Require(disk.BlockSize == 4096 && disk.Content.Length == size, "4Kn creation geometry");
            Fill(disk.Content, 0, 8192, 0x27);
            Fill(disk.Content, size - 4096, 4096, 0x69);
            disk.Content.Flush();
        }
        using (var disk = new VDisk(path, FileAccess.ReadWrite))
        {
            Fill(disk.Content, 4096 - 7, 19, 0x41);
            Fill(disk.Content, 32L * MiB - 137, 8192, 0xa5);
            disk.Content.Flush();
        }
        using var reopened = new VDisk(path, FileAccess.Read);
        Require(reopened.BlockSize == 4096 && reopened.Content.Length == size, "4Kn reopen geometry");
        byte[] data = new byte[MiB];
        for (long pos = 0; pos < size; pos += data.Length)
        {
            reopened.Content.ReadExactly(data);
            for (int i = 0; i < data.Length; i++)
            {
                long at = pos + i;
                int want = at >= 4089 && at < 4108 ? 0x41 :
                    at < 8192 ? 0x27 :
                    at >= 32L * MiB - 137 && at < 32L * MiB - 137 + 8192 ? 0xa5 :
                    at >= size - 4096 ? 0x69 : 0;
                if (data[i] != want) throw new InvalidDataException($"4Kn {mode} mismatch at {at}");
            }
        }
        Console.WriteLine($"PASS 4Kn {mode} full logical readback, unaligned edits and untouched sectors");
    }

    private static void CheckLayer(string path, byte[] expected)
    {
        using var disk = new VDisk(path, FileAccess.Read);
        using var raw = new MemoryStream(expected, writable: false);
        Require(disk.Content.Length == raw.Length && Hash(disk.Content) == Hash(raw),
            "Differencing readback mismatch: " + Path.GetFileName(path));
    }

    private static void RejectChain(params VImage[] images)
    {
        try
        {
            using var invalid = new VDisk(images, Ownership.None);
        }
        catch (ArgumentException) { return; }
        throw new InvalidDataException("Invalid explicit VHDX chain accepted");
    }

    private static void VhdxChain(string root)
    {
        string parent = Path.Combine(root, "base.vhdx");
        string child = Path.Combine(root, "child.avhdx");
        string leaf = Path.Combine(root, "leaf.avhdx");
        byte[] bytes = new byte[(int)Capacity];
        new Random(396).NextBytes(bytes.AsSpan(0, MiB));
        new Random(397).NextBytes(bytes.AsSpan(bytes.Length - MiB));
        Create(parent, "dynamic", Capacity, disk =>
        {
            disk.Content.Write(bytes, 0, MiB);
            disk.Content.Position = Capacity - MiB;
            disk.Content.Write(bytes, bytes.Length - MiB, MiB);
            disk.Content.Flush();
        });
        string original = PhysicalHash(parent);
        CheckLayer(parent, bytes);
        Require(!File.Exists(child) && !File.Exists(leaf), "Existing chain fixture");
        using (var disk = VDisk.InitializeDifferencing(child, parent))
        {
            Fill(disk.Content, 509, 1027, 0x51);
            Fill(disk.Content, 17L * MiB, 512, 0xbe);
            disk.Content.Flush();
        }
        bytes.AsSpan(509, 1027).Fill(0x51);
        bytes.AsSpan(17 * MiB, 512).Fill(0xbe);
        CheckLayer(child, bytes);
        string middle = PhysicalHash(child);
        using (var disk = VDisk.InitializeDifferencing(leaf, child))
        {
            Fill(disk.Content, 1024, 512, 0x73);
            Fill(disk.Content, Capacity - 513, 513, 0x19);
            disk.Content.Flush();
        }
        CheckLayer(child, bytes);
        bytes.AsSpan(1024, 512).Fill(0x73);
        bytes.AsSpan(bytes.Length - 513).Fill(0x19);
        CheckLayer(leaf, bytes);
        using (var last = new VImage(File.OpenRead(leaf), Ownership.Dispose))
        using (var first = new VImage(File.OpenRead(parent), Ownership.Dispose))
        {
            Require(last.NeedsParent && !first.NeedsParent &&
                last.ParentUniqueId != first.UniqueId, "Invalid negative test setup");
            RejectChain(last);
            RejectChain(last, first);
        }
        Require(original == PhysicalHash(parent) && middle == PhysicalHash(child),
            "A differencing operation changed an ancestor");
        Console.WriteLine("PASS VHDX/AVHDX three layers, inherited data, missing/wrong explicit parent refusal, unchanged ancestors");
    }
}
