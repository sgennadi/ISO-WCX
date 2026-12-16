// Native ABI v5: one image clone, one ordered batch, one full final verification.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

internal static unsafe partial class Exports
{
    [StructLayout(LayoutKind.Sequential)]
    public struct BatchOperation
    {
        public uint Operation, PathChars, PayloadChars, Reserved;
        public ushort* Path;
        public ushort* PayloadPath;
    }

    [UnmanagedCallersOnly(EntryPoint = "du_edit_batch", CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int EditBatch(ushort* source, uint sourceChars, ushort* destination, uint destinationChars,
        uint partition, uint kind, BatchOperation* operations, uint count,
        delegate* unmanaged[Cdecl]<uint, uint, uint, ulong, ulong, nint, int> cb, nint context,
        uint* failedIndex)
    {
        if (failedIndex == null) return Invalid;
        *failedIndex = uint.MaxValue;
        // A bounded number of open payload files, not a bound on total payload bytes.
        if (kind is not (1 or 2) || operations == null || count == 0 || count > 1024) return Invalid;
        var edits = new List<EditSpec>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        try {
            for (uint i = 0; i < count; ++i) {
                *failedIndex = i;
                BatchOperation op = operations[i];
                string? name = GuestPath(op.Path, op.PathChars, false);
                if (op.Reserved != 0 || op.Operation < 1 || op.Operation > 4 ||
                    name == null || !seen.Add(name)) return Invalid;
                if (op.Operation == 1) {
                    string? host = HostPath(op.PayloadPath, op.PayloadChars, false);
                    if (host == null) return Invalid;
                    // All payloads stay locked until the transaction and verification are complete.
                    Stream payload = new FileStream(host, FileMode.Open, FileAccess.Read, FileShare.Read);
                    try { edits.Add(new EditSpec(op.Operation, name, payload)); }
                    catch { payload.Dispose(); throw; }
                } else {
                    if (op.PayloadChars != 0 || op.PayloadPath != null) return Invalid;
                    edits.Add(new EditSpec(op.Operation, name, Stream.Null));
                }
            }
            *failedIndex = uint.MaxValue;
            return EditCore(source, sourceChars, destination, destinationChars, partition, kind,
                edits, new Progress(cb, context, uint.MaxValue, count), failedIndex);
        } catch (Exception) { return Io; }
        finally {
            foreach (var edit in edits) {
                try { edit.Payload.Dispose(); } catch (Exception) { }
            }
        }
    }
}
