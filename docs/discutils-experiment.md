# Test-only DiscUtils experiment

Compare the MIT-licensed LTRData.DiscUtils 1.0.91 managed library with
the native ISO-WCX virtual disk and FAT engines and QEMU. The exact
package version is pinned. No production C++, installer, updater, file
associations or release workflows are modified. The experiment neither
mounts images nor accesses physical devices. It uses generated fixtures
exclusively; its .NET executables are not distributed with WCX.

- Windows x86/x64 and Linux x64 managed jobs: fixed and dynamic VHD,
  VHDX and VDI, plus monolithic sparse VMDK. Whole logical SHA-256
  before and after writes crossing a block boundary and in sparse holes.
- NTFS format/create/replace/delete/reopen on GPT VHDX and MBR VHD,
  including Unicode paths and SHA-256 content verification.
- Independent Linux job: QEMU decodes DiscUtils-authored and edited
  images, while DiscUtils independently checks native FAT16 edits to
  QEMU-authored dynamic VHD and fixed VHDX. Compare extraction bytes and
  report three-run median process wall time (includes startup).
- Independent NTFS regression: QEMU raw decode, sfdisk partition geometry,
  and ntfs-3g content/listing after DiscUtils create/replace/delete; no mount.
- Native AOT x86/x64 standalone executable feasibility jobs. A failed
  architecture is an experiment result, not a permission to weaken tests.
  A successful AOT executable does not establish that a Native AOT DLL
  can be safely unloaded from Total Commander or updated in place.

Outside this experiment: arbitrary parent resolution, dirty journals, NTFS ACLs,
>4 GiB file payloads, DLL unloading, Windows TC UI and production
performance. No additional format is thereby enabled in ISO-WCX.
Native dynamic VHDX editing remains outside the currently validated
native writer scope.

Upstream: https://github.com/LTRData/DiscUtils
Packages: https://www.nuget.org/packages/LTRData.DiscUtils/1.0.91

See the separate DiscUtils independent interoperability experiment CI
for actual results. Never interpret a queued or skipped job as PASS.

## Initial CI evidence (14 December 2026)

Five of six jobs passed: managed Windows x86/x64 and Linux x64,
standalone Native AOT Windows x86/x64. The independent job failed at
VHD dynamic decoding: 67,055,616 bytes versus 67,108,864 expected.
QEMU 8.2 selects legacy CHS for unknown creator IDs (DiscUtils writes
`dutl`). Explicit `force_size_calc=current_size` selects the same logical
capacity as DiscUtils; both sizes are reported, and the full unmodified
reference SHA-256 and exact length must still match. Independent NTFS
readback and this correction require a new successful CI run.

- Initial run: https://github.com/sgennadi/ISO-WCX/actions/runs/49398702590
- QEMU implementation: https://github.com/qemu/qemu/blob/v8.2.0/block/vpc.c

## Large virtual-disk regression

The second six-job experiment passed all managed/AOT jobs, seven full
QEMU logical readbacks, native FAT VHD/VHDX edits and independent
ntfs-3g GPT/MBR readback:
https://github.com/sgennadi/ISO-WCX/actions/runs/49464744810

The next test creates a sparse 5-GiB RAW reference on Linux, imports it
into a dynamic VHDX, then reopens it with DiscUtils to write across the
4-GiB boundary and into an unallocated block above that boundary. Python
constructs the expected bytes separately. The native WCX reader checks
both writes, preserved neighbouring data, untouched holes, and the final
logical sector. QEMU must decode the complete 5-GiB logical image with
an exact length and matching SHA-256. This is a disk-capacity test, not
yet a greater-than-4-GiB filesystem file or native dynamic VHDX write test.
All six jobs including the large regression passed in
https://github.com/sgennadi/ISO-WCX/actions/runs/49511791215

## Independent checks on generated images

- Generate fixed and dynamic 128 MiB VHDX disks with 4096-byte logical sectors.
  Reopen and edit across sector and block boundaries. Compare every logical
  byte against an independently constructed reference with the native reader.
- Create a generated base, child and grandchild with DiscUtils. Reopen
  each layer and compare full logical hashes, then verify the physical hashes
  of the ancestors. Require rejection of explicit incomplete and wrong-ID
  chains. The native reader must refuse the child based on parent metadata.
- Preserve a named NTFS data stream across default-stream truncation in both
  GPT and MBR fixtures. Check it independently with ntfscat.

All six jobs passed on PR head c85a592e in
https://github.com/sgennadi/ISO-WCX/actions/runs/49696024941.
The native reader compared both 128 MiB images byte for byte. The 5 GiB
test in that run used native spot checks and a complete QEMU logical hash.
Only generated fixtures use the library chain resolver.

## Extended native comparison

The Linux test now also compares the entire 5 GiB VHDX against the Python
reference in 1 MiB chunks. After the QEMU hash check it changes just the
last byte of the disposable decoded RAW copy. The native comparison must
report offset 5368709119 and leave the VHDX hash unchanged.


## Native AOT shared DLL ABI experiment

The Windows Native AOT matrix additionally builds DiscUtilsNative.dll and
loads its C ABI from a native MSVC executable of the matching bitness.
The test checks fixed/dynamic 512-byte and 4096-byte sector VHDX images,
full logical byte comparisons, Unicode paths, stale handles, malformed
images, explicit parent refusal and physical SHA-256 before and after.
The DLL opens read-only file streams and does not follow parent locators.
It is experimental, not the production WCX plugin or a write engine.

Native AOT shared libraries are self-contained but cannot be unloaded:
https://learn.microsoft.com/dotnet/core/deploying/native-aot/libraries
A future TC integration must keep the DLL loaded until host process exit
or use a separate worker process. No in-place DLL update while loaded.
The artifact is test-only; success requires both native host jobs to pass.


## Native ABI v2: read-only filesystem access

The v1 native Windows DLL jobs both passed in
https://github.com/sgennadi/ISO-WCX/actions/runs/49785772314
(x64 1,410,560 bytes; x86 1,212,416 bytes).

ABI v2 adds explicit zero-based partition selection, NTFS/FAT detection,
directory listing with caller-owned UTF-16 output, file length and bounded
file extraction. Each disk session owns at most one guest filesystem and
automatically releases it on close. No Windows volume mount, host device,
write access, ADS access or automatic parent lookup is added. CI tests
NTFS GPT Unicode file names plus independently authored FAT16/FAT32
layouts, including a fragmented file and nested paths. Physical source
hashes must remain unchanged; this is not yet production TC integration.

The first ABI v2 run passed NTFS on both architectures, but FAT root listing
failed. The upstream FAT DirectoryExists implementation recognizes its root
as an empty string, not a backslash. Normalize to the empty guest path and
retain the same independent FAT assertions; log the exact status on failure.

The corrected ABI v2 x86/x64 jobs passed NTFS GPT, FAT16 and FAT32,
full file extraction, cleanup and unchanged physical SHA256 in
https://github.com/sgennadi/ISO-WCX/actions/runs/49851040299.

## Additional disk formats via the same ABI

Extend read-only open to fixed/dynamic VHD and VDI, plus binary embedded-
descriptor VMDK. Explicit layers prohibit differencing VHD/VDI and the
VMDK stream constructor rejects external extents and parent chains.
The native host now compares all generated logical bytes and exercises
NTFS MBR on VHD as well. No writing or production dispatch is enabled.

All six DiscUtils jobs passed additional VHD/VDI/VMDK raw byte readback and
NTFS MBR in https://github.com/sgennadi/ISO-WCX/actions/runs/49851783597.

## ABI v3 experimental out-of-place writes

The new du_edit_copy export makes a full sibling temporary copy of a
standalone VHDX then applies one filesystem operation, reopens and verifies
the result, and publishes a new destination using a no-overwrite rename.
The original is never opened for writing. No automatic parent resolution,
in-place commit, recursive delete or ADS path is accepted. File payloads
are bounded to 16 MiB for this ABI proof; no streaming, batch editing,
power-loss guarantee, arbitrary filesystem integrity verification or TC
production writer integration is claimed. CI exercises NTFS/FAT16/FAT32
replace/add/mkdir/delete/rmdir, refusal and cleanup with unchanged originals.

ABI v3 passed all six DiscUtils jobs:
https://github.com/sgennadi/ISO-WCX/actions/runs/49853058023.

## ABI v4 streaming file input and cancellation

du_edit_copy_file accepts a host file path rather than a caller-sized
memory buffer. It retains a read-only sharing lock on payload and image,
streams bounded 1 MiB chunks, uses 64-bit counters, and verifies every
output byte before publishing a new destination. The optional synchronous
C callback reports physical copy, guest write and verification progress;
returning nonzero rolls back the temporary output in any phase.
Native x86/x64 host tests 24 MiB + 37 bytes on NTFS and FAT32, with
cancellation in each phase. The original in-memory API retains its 16 MiB
limit. Real >4 GiB guest-file tests, multi-operation batch, sparse cloning,
crash recovery and production TC integration remain separate tasks.

ABI v4 streaming and cancellation passed both Windows architectures:
https://github.com/sgennadi/ISO-WCX/actions/runs/49863623089.

## ABI v5 ordered batch edits

du_edit_batch locks every payload before copying the image, applies the
ordered list through a single open guest filesystem, reopens the staged
image and verifies each final result, then publishes a new destination.
One physical clone per batch; no publication on a late operation failure
or cancellation. The callback identifies phase and operation index, and
the return value includes the failed operation index. Duplicate guest
paths (case-insensitive) are refused, and batch size is bounded to 1024
open payload files/operations. Paths relying on filesystem aliases or
conflicting final states remain outside the validated scope. Tests exercise
NTFS, FAT16 and FAT32 with two adds, mkdir, delete, late failure and
verification cancellation. No in-place publication or production integration.

ABI v5 passed both native DLL jobs on NTFS, FAT16 and FAT32:
https://github.com/sgennadi/ISO-WCX/actions/runs/49867549439.

## ABI v5 large NTFS guest-file regression

A separate dynamic 6 GiB GPT VHDX fixture receives exactly 4 GiB + 37
bytes through the native streaming ABI. Each 1 MiB block contains its
64-bit block index to expose 32-bit truncation or wrap. The DLL verifies
the complete payload before publication; the C++ host reopens and compares
every byte, checks EOF and the original file, and reports elapsed wall time.
Both architectures must run the test without a skipped low-space fallback.
The original fixture is included in the workflow's physical SHA-256 check.

The first large-file run failed on both architectures at 30,408,704 bytes.
The fixture now explicitly formats the largest GPT partition and asserts
that it exceeds 5 GiB, rather than assuming the first GPT entry is data.
The native host selects the partition containing the unique fixture marker.

The corrected large-file run passed both native DLL architectures,
including exact 4,294,967,333-byte readback and unchanged source hashes:
https://github.com/sgennadi/ISO-WCX/actions/runs/49884445174.

## Sparse physical cloning (ABI unchanged)

On Windows the new, empty staged file is marked sparse through FSCTL_SET_SPARSE.
The clone reads all physical bytes in 1 MiB chunks and writes only chunks
containing nonzero bytes; logical file length and progress are unchanged.
If sparse marking fails, use the original dense copy. The guest writer,
verification, no-overwrite publication and cancellation remain unchanged.
CI checks a generated VHDX with a 128 MiB zero tail and two nonzero markers,
complete tail readback, source preservation, actual host allocation savings,
and cancellation within the zero range. This does not yet implement ReFS
block cloning, allocated-range queries or production WCX integration.

Sparse physical cloning passed both native DLL jobs; test logical length
153,092,096 bytes, allocated 14,680,064 bytes, unchanged source SHA256:
https://github.com/sgennadi/ISO-WCX/actions/runs/49890397026.

## WCX bridge preparation

The reusable C++ adapter in src/discutils_bridge.cpp validates the complete
ABI v5 export table and loads exclusively from a caller-supplied absolute
installation directory with restricted dependency search. The module is
pinned until process exit, never freed. An RAII disk session closes opaque
handles; typed batch operations preserve UTF-16 storage for the synchronous
call. Native host tests now exercise this same adapter on both architectures,
including missing/relative directory refusal, repeated loading, RAII cleanup,
and out-of-place transactional batch. No production dispatch, installer or
update manifest is enabled yet; signed package validation and safe original
replacement must precede WCX write routing.
The root CMake option ISO_WCX_EXPERIMENTAL_DISCUTILS_BRIDGE defaults OFF;
when enabled it compiles the bridge into iso_disc without changing dispatch.

The C++ bridge passed all six CI jobs:
https://github.com/sgennadi/ISO-WCX/actions/runs/49977445720.

## Recoverable publication prototype

The bridge can hold a read/delete-access handle to the original with only
read sharing, preventing competing writes and renames throughout staging.
The DLL allows delete sharing on its read-only source handle to coexist
with that guard. After successful verified batch editing, both file handles
must be ordinary single-link files with no named streams; DACL is copied.
Handle-based no-overwrite rename moves the original to an explicit sibling
backup, then the verified stage to the original name. The backup is retained.
On a publication conflict the original is restored only if its name is
vacant; otherwise both recovery paths are retained and reported. This is
not a crash-atomic swap; a crash between renames can require manual restore.
Trusted local directory, simple host attributes, no production dispatch,
no owner/group/SACL or full host metadata preservation claim. CI checks
backup byte equality, lock and collision refusal, and cancellation.

Additional regression cases inject a competing backup name during guest
verification (after preflight), check exact original bytes and the verified
stage on refusal, and reject source hardlinks and NTFS named streams.
These tests do not simulate a power cut between renames.

Both Windows architectures and all six jobs passed the recoverable
publication regressions: https://github.com/sgennadi/ISO-WCX/actions/runs/49979657188.

## ABI v6 partition geometry and routing guard

The DLL exports exact partition byte ranges with a stream-size cross-check.
The C++ loader requires ABI v6. A separate portable routing guard requires
complete one-to-one interval correspondence, rejecting duplicates, overlaps,
misalignment, overflow and mismatched counts. WCX sorts entries by LBA;
DiscUtils ordering must not be assumed identical. Tests compare MBR/GPT
fixture bytes with the reported ranges and exercise reordered/malformed sets.
This is preparation only: production WCX dispatch remains disabled and the
geometry proof still needs to be bound to the locked write transaction.

ABI v6 passed all six jobs, including both native DLL architectures and
one- and two-partition MBR/GPT fixtures: https://github.com/sgennadi/ISO-WCX/actions/runs/49984171057.

## ABI v7 checked write transaction

The new checked batch export copies the caller's complete expected byte
ranges, capacity, sector size and selected index before starting. The
managed writer binds the target by exact range under its original file
handle, before cloning, on the staged disk before mutation, and again on
independent reopen before verification. The legacy index-only exports are
retained for experimental callers. The C++ recoverable publication helper
accepts the same proof under its exclusive source guard. Tests exercise a
reversed two-partition table, wrong unselected range, duplicate and capacity
mismatch with no clone, and a checked original replacement. Production
WCX dispatch, independent parser integration and packaging remain disabled.


## Native WCX plan (read-only)

The standalone planner resolves partitionN using native panel order, carries
the complete range proof, probes FAT/NTFS, and translates ordered add/replace,
mkdir and file/empty-directory deletion to ABI operation codes. It rejects
cross-partition batches, duplicate names, missing ancestors, roots, and
reparse-marked entries. Initial requested names are limited to ASCII; native
listing and the checked DLL transaction remain separate proofs. This is not a
write authorization or production dispatch. CI checks independent FAT16,
FAT32 and NTFS plans and original physical SHA256.

The initial planner CI compiled successfully and both DLL architectures passed,
but the real DiscUtils NTFS fixture failed native recognition. Without a boot
code buffer, the formatter writes a zero jump and zero 55AA trailer. The
native reader now separately recognizes this narrowly defined 512-byte-sector
data-only BPB profile only with a byte-identical backup at the partition end.
All existing MFT, bounds, name, stream and index validations remain in place.
Synthetic tests include the matching backup and five corruption/refusal cases;
the real fixture remains in CI (not replaced by the synthetic test).


## WCX-to-DLL staging integration prototype (ABI v7)

The experimental root target now provides stage_wcx_batch. It holds the
source and payload read guards before native planning, constructs the full
independent partition proof, converts the ordered requested names to the
checked DLL ABI and stages to a new sibling path. It never replaces the
original. After the DLL reports success, the native reader separately
verifies the complete selected namespace (exact names, types and lengths),
full partition geometry and each written default stream byte-for-byte with
bounded memory. A failed independent verification retains the stage but
reports failure, not permission to publish. It does not yet compare all
untouched streams or metadata, and ASCII-only requested guest names remain.
The added Windows x86/x64 integration test covers FAT16, FAT32, single-partition
NTFS and a 6 GiB multi-partition NTFS fixture; it checks source locks,
cancellation, collision, add/replace/mkdir/delete/rmdir and wrong same-size
payload rejection. CI compares original physical SHA256. Native readback does
not yet have a separate cancellation callback. Production dispatch,
automatic replacement, signed packaging and updater integration remain disabled.

## Verified recoverable WCX publication prototype

The native VHDX parser now accepts a bounded read-only physical callback,
used with the existing Windows file handle rather than reopening the path.
The integrated replace_wcx_batch prototype keeps the original read/delete
guard from preflight through publication; the independently verified stage
is held by its own read/delete/DACL handle through the no-overwrite renames.
An explicit backup retains the original bytes. A collision refuses publication
and leaves the verified stage; failed second rename attempts rollback without
overwriting a competing pathname. This is a recoverable two-rename sequence,
not a crash-atomic swap; all earlier trusted-local-directory, metadata and
native readback limitations apply. Production dispatch/package/update remain
disabled. CI adds cancellation, a late backup collision and end-to-end verified
replacement on a FAT16 fixture (both Windows architectures), as well as portable
physical callback readback and short-read rejection.

## NTFS root self-link interoperability

On commit 88c6113, both Windows native AOT jobs passed FAT16 and FAT32
staging but failed at NTFS with "unsafe NTFS filename". The Linux independent
planner failed at the same point. DiscUtils NtfsFormatter creates a root
index entry "." referencing the root directory itself. The native reader
now skips only a unique, internally consistent root MFT 5 self-reference
with matching parent, sequence, directory flag and Win32 namespace.
Other dot entries, nested self-links and forged references fail closed.
The synthetic fixture now includes this index entry, alongside corruption
regressions. Real DiscUtils fixtures remain mandatory in CI; this is not
a production write authorization.
The index-entry bounds check also requires room for a child pointer before
subtracting its size. The FAT replacement test runs before the NTFS fixtures
so its result remains visible if later NTFS verification fails.

## Verified results and test-only WCX dispatch

Commit 30bf8c1 passed all six DiscUtils CI jobs:
https://github.com/sgennadi/ISO-WCX/actions/runs/50673182596.
Both Windows Native AOT architectures passed FAT16/FAT32 and single- and
multi-partition NTFS staging, recovery/backup collision, cancellation and
unchanged original SHA256; the Linux independent planner passed.

A separate opt-in CMake switch ISO_WCX_EXPERIMENTAL_DISCUTILS_DISPATCH
(default OFF, requires the bridge) routes WCX PackFiles/DeleteFiles for
VHDX to the validated DLL transaction. The DLL is resolved from the WCX
module directory, not the current directory or the image directory. There
is no fallback after a refusal. The path creates a unique sibling stage
and retained backup. DeleteList's missing type is inferred only from the
locked native tree. Nonempty directories require explicit, ordered
child removals. F7 requires an empty source directory. CI now additionally
loads the actual experimental WCX DLL and invokes its Unicode exports on
FAT16 and NTFS. The test checks cancellation, source sharing violations,
backups, independent readback and directory deletion. ANSI uses the same
common dispatch but is not yet separately host-tested.

This is not a production TC release. Open WCX virtual reader handles may
block the DELETE-access guard; the test requires the source to remain
unchanged in that case. Safe invalidation/refresh of open panel handles,
Unicode guest edit names, recursive directory packing, full untouched
metadata/stream preservation, native cancellation during readback,
signed packaging and updater integration remain outstanding.

## Open WCX VHDX panels in the opt-in test build

Before a VHDX edit, the adapter takes a nonblocking open/edit gate and
leases every matching in-process VHDX panel (file identity comparison
also covers aliases). Only when all are idle does it destroy their
readers, releasing the source handle. A read or extraction in progress
causes refusal; no other panel is invalidated in that case. It rejects
new VHDX opens and probes during the edit, and rejects reentrant edit
dispatch rather than waiting on the callback thread. The registry removes
closed handles before freeing the state. The old enumeration is deliberately
invalidated, including after a later refused/cancelled edit, so the host
must reopen the archive. It never redirects an old cursor to a new image.
External locks remain a hard refusal. The existing host contract still
requires that a caller not close a handle concurrently with its own
active ReadHeader/ProcessFile call.

Windows x86/x64 CI exercises both open panels, F7/F5/Delete while panels
are open, stale-read refusal, fresh listings and edit attempted inside an
extraction callback. The experimental WCX also suppresses automatic
update probes. On passage of all experiment jobs CI uploads a single
dual-architecture lab ZIP with matched WCX/DLL pairs in separate folders
and SHA256 manifests. No installer, association change, production
release, or updater publication is performed. Real TC UI refresh and
all previously noted data preservation and namespace limitations remain
unverified; this is for disposable image copies only.

## Actual Total Commander acceptance gate

The opt-in combined WCX/DiscUtilsNative lab package now requires the same
built binaries to be exercised through official, SHA-256-pinned and
Authenticode-validated Total Commander 11.58.1 (Win32 and x64) on disposable
interactive Windows CI. The harness registers VHDX in its isolated INI and
uses the host's actual F5 add/replace, F7 and Delete commands on generated
FAT16, FAT32 and NTFS GPT images. It saves a screenshot and requires the
WCX journal, a new byte-exact sibling backup, and independent native
namespace/payload verification after each edit. Each new operation reopens
the guest in a fresh TC process so stale panels cannot be mistaken for
valid results. A failed or blocked UI case prevents the combined lab ZIP.
No result is claimed until the new workflow completes successfully.
This gate is not a general GUI, accessibility, high-DPI, crash-atomicity,
host metadata, or production-updater certification. The default production
switches remain OFF pending those requirements.

## Protected logical disk readback

The experimental publication gate compares the locked original to the
independently opened staged VHDX, byte for byte across the complete
logical address space outside the selected partition. This includes
boot code, MBR/GPT metadata, unallocated gaps, other partition contents
and trailing logical sectors. It uses bounded 1-MiB chunks, ignores
changes to physical VHDX allocation metadata, and allows cancellation
during the extra comparison; verification refusal retains the unpublished
stage and never permits the original rename. The real TC test's native
verifier uses this same two-reader gate. This still does not certify
unchanged file streams or metadata *inside* the edited partition.

## Untouched default streams (follow-up experiment)

In addition to the previous two-reader transaction gate, the locked
source and staged native FAT/NTFS readers independently extract every
regular file that is expected to remain and was not explicitly written.
They compare exact declared byte counts and a fixed-block SHA-256 chain
(64 KiB, starting from a zero digest, hashing the previous digest and
each block). This fingerprint is independent of extractor write sizes;
it is not a conventional whole-file SHA-256. It uses bounded buffers,
does not write guest streams to host temporary files, and includes both
stream reads in the transaction-wide progress total. Cancellation from
inside an extraction propagates as EditCancelled, never publication.

Synthetic, independently constructed VHDX fixtures include same-size
mutations of untouched FAT16/FAT32 long-name and multi-block nested
files, and NTFS resident, Unicode-named and sparse default streams.
Each mutant satisfies the previous namespace/edited-payload gate but
must fail the new two-reader gate. Positive cases and in-stream
cancellation are required; fixture hashes are checked after verification.
The actual TC GUI acceptance uses the same transaction gate and remains
mandatory on both architectures.

The same two-reader gate also compares metadata for every listed entry except
the requested edit targets and each of their ancestors (directory metadata may
legitimately change with its children). FAT supplies the listed attributes and
last-write DOS date/time; NTFS supplies the FILE_NAME attributes and its
creation, modification, MFT-change and access timestamp tuple. Independently
constructed same-size mutations prove that the preceding namespace and stream
checks alone accept these changes while the metadata gate refuses them.

For every entry that remains after the batch, the locked source and staged
NTFS readers also enumerate the exact named DATA stream names and sizes, then
fingerprint both copies with the same bounded and cancellable stream gate.
Resident Unicode-named and multi-block nonresident ADS fixtures attached to a
default-stream replacement target cover byte changes, first/last blocks,
stream renaming and cancellation. A default-stream replace must therefore
preserve its existing ADS; new, missing or renamed streams refuse publication.
Compressed or encrypted named streams fail closed.

This does not authorize ADS creation, replacement or deletion and does not
certify ADS security descriptors, ACLs, metadata absent from the native
listings, reparse metadata, Unicode edit targets, crash recovery or large-image
performance. Default production switches, release and automatic Update remain
unchanged.
