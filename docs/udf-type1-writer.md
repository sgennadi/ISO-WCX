# Native UDF Type-1 Writer — ISO-WCX Preview

The WCX plugin supports **in-process edits on nonhybrid UDF-only 2048-byte
Type-1 optical images**. It does not mount the image or require external
executables, disk drivers or parser DLLs. This is an experimental write mode,
not universal UDF 1.02–2.60 editing.

## Reading this guide

The opening sections describe the original standalone physical Type-1 writer.
Later subsections expand only specific validated profiles, including VAT,
Type-1 mastering, fixed-size Bridge, Sparable, and RRIP/Joliet. Do not apply
an early profile's restrictions to all later profiles, or combine supported
features across profiles without an explicit implementation. For a concise
current matrix see [Bridge editing](udf-bridge-edit.md).

## Supported writes

- Replace existing regular files and grow/shrink within their previously
  reserved FE/EFE embedded capacity or recorded ShortAD runs. For a file
  containing multiple ShortADs, replacement may additionally extend the
  **final recorded ShortAD** into its already allocated final sector (up to
  the 30-bit ShortAD length limit), without modifying preceding extents or
  reserving bitmap blocks. Expanding an earlier extent, allocating more
  blocks during replacement or changing the ShortAD count is unsupported.
  Supports nested paths and streamed verification.
- Delete an existing regular file by setting its FID Deleted bit and updating
  descriptor CRC/checksum. On supported bitmap-equipped Type-1 volumes,
  deletion also zeros the 16-byte FID ICB reference, wipes the orphan FE and
  every recorded ShortAD sector **in the staged image**, marks those blocks
  free in the Space Bitmap and increments the LVID free count. The LVID
  file counter is decremented where ImplementationUse provides one.
  Every extent must have exactly one verified owner and be recorded as
  allocated. Previously deleted FIDs with stale ICB references block
  unsafe reclamation. On legacy images **without a writable bitmap**, only
  logical deletion remains supported and no sectors are reclaimed.
- Create **multiple regular files and empty subdirectories in one atomic
  transaction** under compatible embedded or single-ShortAD parents. Its size is bounded by
  image/partition capacity, available bitmap blocks and the finite number of
  ShortAD slots in a File Entry. Files up to 1872 bytes use an embedded FE;
  larger files can use multiple **fragmented** ShortAD runs, each with a
  legal 30-bit extent length. The stream/verification logic uses bounded
  buffers instead of a second extracted multi-gigabyte file.
- Create several empty subdirectories, including nested parents, in the
  same transaction. Child paths can appear before their parent mkdir changes;
  planning orders them by depth and rejects missing parents.
- Automatically relocate an embedded parent directory to a ShortAD run when
  its inline FIDs exceed FE capacity. Grow existing ShortAD directories to
  larger **contiguous** extents, up to the 8 MiB directory-data limit.
  All FIDs remain four-byte aligned and tightly packed, including records
  that straddle logical-sector boundaries. TagLocation is recalculated from
  the sector where each descriptor begins.
- Reuse verified, previously deleted file FID slots without expanding the
  parent directory. Only Deleted FIDs with an entirely cleared ICB, a valid
  descriptor tag/CRC, correct TagLocation and four-byte alignment qualify.
  Exact-size replacements keep zero ImplementationUse; a sufficiently larger
  slot may carry a zero-padded ImplementationUse region with its required
  32-byte EntityID. Unsafe leftover spans (1–31 bytes) are never split or
  repurposed. Multiple new files can reserve different slots in one batch;
  newly deleted FIDs are not reused until a later transaction. The original
  directory logical length and unrelated FID offsets remain unchanged.
  If no suitable slot exists, the writer still appends normally.
- Reclaim **superseded directory data extents** and **newly deleted regular
  file FE/ShortAD allocations**, each after exclusive-ownership verification.
  File sectors are scrubbed and released only after all new FE/ShortAD and
  directory allocation planning completes. Therefore, a newly deleted
  file's blocks become available to the **next transaction**, never to
  another addition within the same batch. Update bitmap/LVID and directory
  FE LogicalBlocksRecorded atomically.
- Encode newly created names with OSTA CS0 (BMP Unicode including Cyrillic and
  Hebrew; non-BMP names intentionally rejected in this write mode).
- In one **mixed atomic batch**, create new files/directories, replace
  existing regular files within their already reserved FE/ShortAD capacity,
  and logically delete existing regular files. Apply deleted FIDs to the
  same parent payload that receives appended FIDs (including embedded FE
  parents and relocated external directories); update CRC/TagLocation
  together. All new FE/FIDs, data extents and parent relocations are planned
  together; update the bitmap and closed LVID **once** with aggregate
  allocated/reclaimed sectors, unique IDs and file/directory counters.
  Deleted files' blocks are released only when uniquely owned and all
  allocation descriptors validate. Reclamation happens after new allocations
  are planned, preventing same-batch reuse. Stage the image once, reparse it
  and verify **every** new/replaced file and deletion before atomic replacement. Cancellation or any
  failed change leaves the original image unchanged.
- If a single path occurs more than once in a mixed batch (including delete
  then recreate at that same path, or case-only collisions), reject the
  entire transaction rather than depending on operation ordering.

## Write preconditions

- UDF-only image, empty 16-sector system area, no ISO/UDF Bridge and no
  bootable/hybrid system-area rewriting.
- 2048-byte logical sectors, one physical Type-1 partition map, validated AVDP,
  File Set Descriptor, LVID and descriptor tag CRC16/checksums.
- New allocations require exactly one independently validated UDF
  unallocated-space representation and a closed LVID: either
  (a) a Space Bitmap Descriptor (tag 264) up to 8 MiB, including
  multi-sector maps, or (b) a single-block Unallocated Space Table Entry
  (tag 263) with ordered, nonoverlapping type-1 ShortAD free runs.
  The table writer uses a bounded virtual map in memory and writes only the
  existing tag-263 table extent, updating its CRC; it NEVER fabricates a
  tag-264 bitmap or assumes unreferenced zero data is free. All new ShortAD
  runs must fit the original table's available descriptor bytes.
  Bitmap tag CRC coverage is preserved for bitmap media; both formats
  must agree with the LVID free-block count.
  A free FE block and enough allocator-authorized space are mandatory.
  File data may use multiple noncontiguous ShortAD runs within available FE
  descriptor slots; parent-directory relocation still requires **one
  contiguous** extent. AED continuation writing, sparse extents and
  overlapping allocations remain unsupported.
- No VAT, Metadata Partition, Sparable partition, hard links, unrecorded or
  sparse extents, AED-continuation allocation, conflicting allocator edits,
  or symlink source files. A volume without either usable allocator,
  one with only a Freed Space Table/Bitmap, or one whose tag-263 table
  requires an allocation-extent continuation remains read-only for creation.
  If new allocations fragment the free list beyond the current tag-263 table
  capacity, the transaction aborts before committing any image changes.
- A sibling temporary workspace on the **same filesystem** is mandatory.
  The writer first tries filesystem-level copy-on-write staging (Linux
  `FICLONE` or Windows `FSCTL_DUPLICATE_EXTENTS_TO_FILE`, only for aligned
  supported filesystems); if unavailable, it falls back to the existing
  sparse buffered copy, requiring sufficient free disk space. Never use
  a hardlink or modify the original image in place. Set
  `ISO_WCX_UDF_FORCE_SPARSE_STAGE=1` to force the slower fallback for
  diagnostics or interoperability troubleshooting. This only changes
  performance, not transactional safety or supported file formats.

## Explicitly unsupported

Renaming, removing directories, editing ISO/UDF Bridge metadata,
delete-and-recreate of the same path in one batch, directory growth beyond
8 MiB, automatic reclamation of **old** logically deleted/orphaned files,
bitmap descriptors larger than 8 MiB, sparse/unrecorded
file extents, chained AED writing, non-BMP new names and any
VAT/Sparable/Metadata writer.

A rejected mutation, validation failure or cancellation must leave the
original image byte-for-byte unchanged.

## Staging performance

All UDF edits still use a private sibling staging file and final atomic
rename. When the backing filesystem supports reflinks or aligned block
cloning, the original file data is shared copy-on-write until modified,
avoiding a complete sequential copy of large image data. Cloning may not be
supported by the filesystem, Windows build or image alignment: in that case,
the prior sparse streaming copy is used automatically.

The cross-platform `udf_stage_clone_sparse_parity` test compares every byte
of final images produced by automatic and forced sparse staging, checks that
an independent hardlink observer of the original inode is untouched, tests
rollback and extraction, and checks cleanup of temporary workspaces. A
separate non-gating 512-MiB benchmark reports wall-clock times on Linux and
Windows without asserting unreliable absolute speed improvements. The full
UDF >4-GiB independent 7-Zip SHA-256 check remains mandatory.

## Validation

Synthetic fixtures check FE/EFE and multi-ShortAD replacement, final-ShortAD
in-place growth, rejected over-allocation, FID deletion, fragmented file
allocation, mixed atomic create/replace/delete batches with nested
directories, embedded/external FID relocation, exact-size and padded deleted
FID slot reuse, repeated add/delete cycling without directory growth,
exclusive FE/ShortAD reclamation, wiped sectors and next-transaction
allocation reuse, stale deleted-FID alias rejection, tag CRC,
bitmap/LVID accounting, Unicode and atomic rollback. CI independently generates UDF 1.02 HD/DVD-RAM images
with `mkudffs` and validates changes via `udfinfo` and 7-Zip. A dedicated
CI job creates, grows, rejects an overrun and replaces a file larger than
4 GiB, checking complete independently decoded 7-Zip SHA-256 each time.
Both UDF interoperability workflows run on matching PRs and pushes to main,
with a manual dispatch option. These external programs are CI-only and are
**not** runtime dependencies. Manual Total Commander GUI coverage and broader
real-disc interoperability remain necessary before stable write support.

## Source provenance

UDF bitmap conventions, allocation strategies and large-media edge cases
were reviewed against [pali/udftools](https://github.com/pali/udftools).
Its GPL-licensed implementation code has not been copied or linked; the
ISO-WCX writer remains a separate C++20 implementation. Independent
`mkudffs` / `udfinfo` / 7-Zip programs remain CI-only.

### Compatibility lesson: multi-sector FIDs

Inspection of [7-Zip's UDF reader](https://github.com/ip7z/7zip/blob/main/CPP/7zip/Archive/Udf/UdfIn.cpp) revealed that directory FIDs must remain a tightly packed four-byte-aligned sequence; arbitrary zero padding between logical sectors makes that independent reader reject the volume. FIDs can span a sector boundary. The native writer therefore avoids injecting sector gaps and updates each FID's TagLocation to the block containing the **beginning** of that descriptor. This behavior is exercised by independent 7-Zip extraction, not inferred from our own parser alone.

## Very large files

The implementation can represent 64-bit InformationLength and split file
content across several 30-bit Short Allocation Descriptors. This is **not**
unlimited capacity: the physical image, UDF partition size, number of FE
descriptor slots and free bitmap runs all impose hard bounds. The writer
streams source content and compares it with independently reparsed staged
extents in fixed-size buffers; it does not extract another multi-gigabyte
temporary file for validation. CI includes fragmented small fixtures, a
real independently formatted file larger than 8 MiB and an over-4-GiB
create/grow/replace test with independently streamed content verification.
This does not imply that all rewritable UDF types are supported: broad
Windows/optical interoperability for files over 4 GiB remains pending.


### Type-2 partition diagnostics and VAT read compatibility

The reader distinguishes the UDF 1.50 VAT ICB (file type 0, 36-byte
EntityID trailer) from UDF 2.x (file type 248, variable-length header).
It validates candidate ICB locations, table bounds, previous-transaction
locations, recorded data extents and every non-hole physical mapping
before accepting a table. A damaged VAT candidate may still be skipped
during **read-only** recovery. Tests cover embedded and external tables,
noncontiguous physical data, prior VAT recovery and malformed candidates.

The Type-1 edit preflight reports VAT, Sparable and Metadata partitions
separately. No Type-1 allocator fallback is permitted.

### Initial VAT append writer (standalone UDF 2.x)

The standalone dispatcher supports batched ordinary file and directory
operations, with a VAT 2.x FE at the last recorded sector of a
write-once image, an open integrity sequence and capacity already
declared by the physical partition descriptor. Embedded or external
physical VAT storage is supported (16 MiB table limit). File data
larger than the embedded FE area is streamed into physical space using
long_ad with partition map 0, as required by UDF 2.01 section 2.3.10.
The replacement FE keeps its virtual TagLocation. The new VAT ICB,
recorded last, refers to the old VAT and remaps only the selected
virtual block. Multiple physical long_ad runs are bounded by the FE
descriptor area and available capacity. The original prefix and all independently parsed root payloads
are verified before atomic commit. Neither damaged historical-VAT
fallback nor zero-filled space authorizes a write.

This is intentionally a narrow backend. EFE,
external allocation continuations,
full/closed sessions, partition growth and coordinated ISO/UDF
bridge VAT writing remain unsupported. Physical data runs that alias
VAT entries, the previous VAT, other files, or the table storage are
rejected. Tests cover embedded-to-external replacement, repeat external
replacement and shrink, including external VAT storage. Multi-GiB VAT
write interoperability still needs dedicated tests. Sparable and
Metadata partition writers are still read-only. Synthetic regression
fixtures exercise repeated append, original-prefix preservation,
independent extraction, cancellation and malformed-table rejection.
Physical disc recording and external-reader interoperability are not
established by these tests.

References: OSTA UDF 1.50 §2.2.10 and UDF 2.60 §2.2.11.


### VAT root namespace updates

Single-file creation and deletion are supported within the validated
embedded root-directory profile. Creation appends a virtual address
rather than recycling a deleted address; the directory and new FE
are appended, the VAT mapping is updated, and the previous session
remains byte-identical. Deletion compacts the root FIDs, marks the
removed virtual address unmapped, and preserves the retired file's
physical data in earlier sessions. File counts and the VAT ICB
UniqueID counter are maintained (OSTA UDF 2.x, section 2.3.4.3 and
the UniqueID rules). The strict input requires consistent live IDs,
FID IDs, file counts in the original root-only profile. A full embedded root
directory is rejected rather than relocated. Tests cover creation,
deletion, re-creation, non-reuse of retired virtual addresses,
transition to external VAT, cancellation and complete old-session
preservation. Legacy VAT 1.50 extended-attribute writing and physical recording remain unsupported.


### VAT nested embedded directories

The standalone VAT 2.x backend traverses and validates the full directory
tree (bounded depth and number of directories). Each directory retains
its own virtual ICB address. Creating a directory writes its mandatory
parent FID, allocates a fresh UniqueID, and increments the parent's link
count. Creation and replacement of regular files inside existing
directories, and removal of files or empty directories, use the same
append-only transaction. Parent FIDs identify the actual parent
including its UniqueID. VAT NumberOfDirectories includes the root,
as required by UDF 2.01 section 2.2.11 and later VAT definitions.
Directory link counts are validated against immediate children.
All prior physical bytes, surviving namespace entries, and newly
written metadata are checked before commit. special ICBs,
and unsupported parent geometry still fail closed.


### VAT atomic batches

One request supports up to 4096 distinct file/directory operations.
Paths are normalized and case-colliding requests are rejected.
Explicit descendant removals are sorted deepest-first and new parent
directories are created before their children, irrespective of the
order supplied by the WCX host. Mixed replacement, creation, and
deletion update one in-memory directory tree, stream each external
payload once, write each modified FE or surviving dirty directory
once, and record exactly one final VAT ICB referencing the original
transaction. All selected replacement sources and the original image
prefix are checked before the single atomic commit. A nonempty
directory removal now expands its validated descendants automatically.
Recreation/replacement of the same normalized
path twice in one batch remain unsupported. A capacity or validation
failure anywhere in the batch leaves the original image unchanged.

### VAT external directory bodies

Directories may use embedded data or recorded virtual ShortAD/LongAD runs. The writer validates every referenced virtual block, FID CRC and virtual TagLocation, rejects metadata aliases, and normalizes valid sector padding. Dirty directories are repacked into fresh virtual blocks when they outgrow the FE, or compacted back into an embedded FE when possible. Retired directory-data mappings are cleared, never reused; all previous physical bytes remain intact. Metadata limits: 8 MiB per directory and 64 MiB aggregate directory metadata, plus the existing namespace and VAT table limits. New external bodies use one contiguous virtual ShortAD with packed, four-byte-aligned FIDs. Regression tests exercise multiple blocks, crossing FIDs, simultaneous root/child growth, repeated changes, shrinking, cancellation after actual staged growth, and malformed AD rejection. EFE, AED chains and unsupported directory allocation types remain read-only.


### VAT recursive directory removal

A directory Delete selects the entire validated subtree, including
external directory-data mappings. Exact selected paths are checked
before expansion, and overlapping directory/child selections are
coalesced. Descendant paths are resolved by canonical component prefix
(not by wildcard matching). The explicit request limit is 4096; the
expanded deletion is bounded by the existing namespace limit. Mixed
batches cannot add or replace objects in a deleted subtree. Internal
directory bodies scheduled for removal are not rewritten: only the
surviving parents, remaining dirty FEs and one final VAT are emitted.
Retired virtual addresses remain unmapped and historical physical bytes
remain byte-identical. Tests exercise deep deletion, external bodies,
overlapping selection, similarly prefixed siblings, conflicting batches
and cancellation after real staged growth.


### UDF 1.50 sequential VAT editing

The standalone sequential writer now also recognizes the restricted
UDF 1.50 profile: NSR02, UDF domain and virtual-map revision 0x0150,
type-0 VAT ICB with zero link count, and a validated 36-byte trailer.
The existing validated append planner is shared with 2.x, but legacy
VAT entry allocation excludes the trailer, which is preserved except
for PreviousVAT ICB. Legacy FIDs do not require the 2.x implementation
use UniqueID field; existing values are preserved and new values are
zero. The writer requires an existing monotonically maintained FE
UniqueID counter and rejects extended attributes, including legacy VAT
LVExtension metadata. Supported operations include file replacement,
creation, directories, batch and recursive removal, and external VAT
storage. Tests use independently constructed type-0 VAT fixtures and
validate the suffix, previous pointer, old-prefix integrity, transition
to external storage, extraction, and rollback. This is not a claim
of complete compatibility with all historical CD-R masters or physical
recording devices. Source: OSTA UDF 1.50 sections 2.2.10, 2.3.6.5,
and 6.10.1.

### Sequential VAT in a split ISO/UDF bridge

The raw UDF reader exposes whether its successfully parsed namespace uses a virtual partition. ISO/UDF dispatch checks this before the equal-length in-place shortcut, which must never modify recorded VAT history. For a nonpartitioned plain ISO/Joliet bridge with bounded El Torito extents, a strict split namespace can use the VAT append planner. Both ISO views must have top-level components disjoint from the UDF namespace and requested targets. Physical UDF payload extents must not overlap protected ISO/boot regions. The staged image is reparsed as an ISO bridge, and every original byte (including ISO VolumeSpaceSize and boot sectors) is verified unchanged before atomic commit. The final LBA contains a new VAT ICB rather than a ROM end anchor. Tests cover equal-length external replacement, batch create, recursive removal, cancellation after staged growth, shared-name rejection and unbounded boot rejection. Rock Ridge/system-use bridge and partitioned MBR/GPT VAT growth remain unsupported. The separate shared-file profile below handles matching regular files.

### Sequential VAT bridge shared-file replacement and removal

Existing regular files that have a matching name and identical single physical extent in UDF and both ISO views may be replaced or removed as a coordinated batch. The existing ISO record coordinator is reused without ROM end-anchor creation. Replacements are always stored externally, including small files, and their new contiguous appended data is shared with ISO/Joliet. The complete original image is compared before coordination; after coordination, only exact planned ISO metadata fields located before sector 256 may differ. VRS, all UDF descriptors and partition bytes, boot data, unrelated ISO files, historical VAT/payloads and newly appended VAT metadata stay protected. The final UDF namespace and replacement sources are verified after ISO coordination. Tests cover equal-length replacement, resizing, small payloads, shared deletion, Joliet, boot, conflicting batches, cancellation and extent mismatch. Shared creation, mixed shared/independent batches, alternate primary names, ISO metadata inside the UDF area, and MBR/GPT VAT growth remain unsupported. Historical UDF transactions remain intact; the ISO namespace itself is updated and is not a historical snapshot.

### Fully mirrored VAT bridge tree remaster

When both ordinary ISO views and the VAT namespace agree on every original path and regular-file extent, the editor can add shared files and directories and mix regular-file replacement/removal in a single append. It rebuilds ISO directory trees and both endian path tables in a bounded zero-filled physical reservation directly preceding the final VAT table/ICB. The reservation is not mapped into VAT; UDF allocation and payload extents are checked independently. Only the planned pre-anchor ISO volume descriptor fields in the old prefix may change. Newly appended UDF FEs, directory blocks and VAT bytes are checked again after ISO coordination, and the resulting ISO/UDF trees and all replacement sources must match before commit. Repeat edits do not patch appended historical ISO directory blocks. Ordinary ISO-representable names, nonempty regular shared files within single ISO extent bounds, and fully mirrored source trees are required. Primary-name aliases, mixed split/mirrored namespaces for tree creation, and MBR/GPT growth remain unsupported. Regression tests cover repeated edits, mixed batches, primary/Joliet path tables, embedded and external VAT storage, bootable fixtures, failed batch and cancellation.


### Recursive mirrored VAT directory removal

The ISO tree planner independently expands exact selected UDF directory
paths to all their descendants after verifying the original ISO/UDF
namespaces. The explicit selections and expanded canonical paths are
separate coordination fields. The strict VAT parser must independently
expand the identical deletion set; mismatch aborts before writing.
Overlapping parent/child selections are coalesced, while missing
explicit paths, case collisions and additions inside a removed
subtree fail closed. The private ISO tree removes children first,
clears non-owning directory references before freeing nodes, and
rebuilds only surviving directory trees and path tables in the new
reservation. The UDF planner retires all removed FEs and virtual
directory data blocks, leaving historical physical bytes intact.
Directory-only mirrored namespaces remain eligible for later appends.
Tests exercise nested external directories, repeated remasters,
overlapping removals, similarly prefixed siblings, VAT map retirement,
path table readback and cancellation. This does not authorize
partitioned VAT, split-tree recursive shared deletion, or Type-1
interpretation of a VAT-only recursive plan.


### Split-namespace MBR VAT bridge

A validated active LBA-zero isohybrid type-0x17 container with
bounded, nonoverlapping independent EFI partitions may grow by an
append-only VAT transaction. ISO and UDF namespaces must be disjoint.
The existing ISO MBR preflight checks boot/partition geometry and
live extents; the VAT writer independently checks the original MBR
and derives the exact new header. Alignment padding is included in
the partition-capacity calculation and inserted before the new VAT
table and ICB, so the last physical optical sector remains the clean
VAT ICB. Only the MBR container's ending CHS and length fields change
in the old image; all UDF history, ISO descriptors, boot and EFI
payloads and the remainder of the prefix stay byte-identical.
Regression tests cover repeated append, external and embedded VAT
tables, exact MBR geometry, rollback, protected ISO paths, capacity
and malformed partition rejection. See the later profiles below for
partially shared MBR and GPT VAT support. Physical boot testing remains
separate from image-level validation.


### Fully mirrored MBR VAT mastering

The validated whole-image MBR profile also permits the fully mirrored
ISO/Joliet/VAT tree coordinator. Add, replace and recursively remove
shared entries through a single append transaction. Cylinder-alignment
padding precedes the reserved ISO directory/path-table area so the
coordinator can derive the reservation independently from the final
VAT ICB. The old image may change only at the exact validated MBR
header and planned ISO descriptor fields; independent EFI partitions,
boot resources, old ISO trees, UDF metadata and historical payloads
remain unchanged. The MBR header and appended VAT blocks are checked
again after ISO coordination, and the staged hybrid geometry is
reparsed. Tests extend the mirrored-tree matrix to MBR with and
without Joliet, embedded and external VAT, repeated remastering,
recursive deletion, cancellation, malformed CHS and EFI-alias
rejection. A paired plain/MBR test proves that a transaction fitting
the declared capacity without alignment is rejected when mandatory
cylinder rounding would overflow it. Later sections extend this support
to partially shared MBR namespaces and GPT.
Physical boot behavior is not established by these image-level tests.


### Split-namespace sequential GPT VAT bridge (initial restricted profile)

A standard 512-byte-sector protective-only GPT with 128 entries of
128 bytes, a trailing nine-optical-sector backup reservation, and
a clean VAT ICB immediately before that reservation may grow. The ISO
preflight validates both GPT arrays, partition/boot bounds and live ISO
extents. The VAT writer independently validates GPT geometry and CRCs,
the exact last recorded VAT and its mappings. Appends begin at the
physical end of the original file; the old VAT and all preceding UDF
sectors are preserved. Only the protective MBR length and primary GPT
header change at the front. The obsolete backup array/header is cleared
and a new identical partition array and CRC-correct backup header are
placed after the new VAT. No partition extent moves. The final staged
GPT is independently reparsed and compared to the expected growth
plan; the full unchanged prefix and appended bytes are verified.
Regression tests cover embedded/external VAT, repeated appends, EFI
payload preservation, cancellation, CRC corruption, nonzero trailer
padding and refusal of damaged current VAT. This does not support nonstandard arrays, hybrid protective MBR
entries, or physical recording. Physical BIOS/UEFI boot remains
unverified.

### Mirrored sequential GPT VAT bridge

The same protective-only GPT profile supports a proven, fully mirrored
ISO/Joliet/UDF tree. The coordinated remaster reserves new ISO directory
and path-table sectors immediately before the final VAT table/ICB, not
inside the trailing GPT. The recorded optical volume excludes the nine
GPT trailer sectors. The VAT backend independently verifies the exact
relocated GPT headers/arrays and all historical bytes outside the
explicit ISO descriptor fields. It rechecks appended VAT metadata after
ISO coordination, then independently validates all live UDF extents
before atomic commit. Regression coverage extends mirrored create,
replace, recursive delete, cancellation and repeated growth across
embedded and external VAT, with and without Joliet; checks GPT CRCs and
unchanged EFI partition data; and rejects corrupt GPT, trailer or latest
VAT bytes.

### Partially shared sequential GPT VAT bridge

For a partially shared ISO/Joliet/UDF namespace, a regular file already
present in all applicable views with the same verified nonempty physical
extent may be replaced or removed atomically. The ISO coordinator
changes only the explicitly planned original record fields (or checked
directory-sector compaction on deletion) and volume lengths. All mutable
historical ISO metadata must precede the UDF anchor at sector 256.
The VAT writer appends a new mapping and verifies the exact relocated
GPT envelope, independent partition contents, old VAT history and all
remaining namespace entries. Repeated edits are supported while the
original ISO directory fields remain in the permitted area. Tests cover
embedded and external VAT, with and without Joliet, repeated replacement,
delete, cancellation, mismatched shared extents, corrupt GPT/VAT and
a CRC-valid GPT partition alias of the shared payload. Partial MBR
coordination uses the fresh-tree profile described below.

### Shared-subtree additions in partially shared MBR/GPT VAT

For the supported sequential MBR and GPT profiles, the ISO/Joliet tree may be a
verified strict subset of the UDF tree. Every existing ISO path must
have a corresponding UDF entry of the same type and each regular ISO
file must have the same nonempty, single contiguous extent in all
applicable views. At least one common regular file must establish the
shared namespace. In this profile a batch may create new files and
directories only beneath an existing shared non-root directory,
including explicitly created descendants in the same batch. The
coordinator independently records all original UDF-only paths and
requires them to remain UDF-only with the same type after remastering;
the VAT backend validates their complete preserved layouts. New root
paths, conflicts with independent UDF entries, ISO-only trees and
unsupported mappings fail closed. Regression fixtures cover repeated nested creation,
preservation of independent UDF files both at root and within a
shared directory, GPT CRCs, path tables, invalid batches and staged
cancellation, with and without Joliet and external VAT storage.
GPT shared-file-only batches with original pre-anchor ISO records
retain the narrower byte-minimal coordinator. MBR partial transactions
always use a fresh ISO directory/path-table reservation, including
replacement and deletion of files whose records precede the anchor.

### Shared-subtree mixed transactions and recursive deletion

The partial MBR/GPT remaster also accepts replacement and deletion of
existing shared paths, including paths whose ISO records were appended
past the original UDF anchor. New entries still require an unambiguous
shared non-root parent. A single transaction may replace a file,
recursively unlink a fully shared subtree, and add another subtree.
The planner checks exact UDF names and case-folded uniqueness; a
directory removal is rejected if any independent UDF-only entry lies
beneath it. The expanded deletion contract is checked again against
the original shared tree before serialization. Both planners validate
identical expanded deletions. The final staged namespace preserves all
independent paths and the VAT backend verifies their original layouts.
Regression coverage includes post-remaster replacements, mixed batches,
overlapping recursive selections, conflicts with independent descendants,
subsequent appends, cancellation, historical byte preservation and GPT
integrity. The MBR matrix seeds the partial tree through the supported
split-namespace MBR writer and verifies cylinder-aligned growth, exact
container length and CHS, an unchanged independent EFI partition,
the final VAT ICB at physical EOF, and rollback for invalid CHS,
unknown partition type, inconsistent length and an EFI payload alias.
The original MBR coordinator and its reservation requirement remain
unchanged. The following profile extends the subset requirement.
New root paths remain ambiguous, and physical boot behavior remains
unverified.

### Mixed bridges with independent ISO-only and UDF-only paths

For the established sequential MBR and protective GPT profiles, the
ISO/Joliet and UDF trees may now overlap without either being a subset
of the other. A common regular file with matching physical extent is
still required. The coordinator classifies original shared entries,
ISO-only paths and UDF-only paths separately, verifies the primary
and Joliet views, and rejects independent ISO payload extents that
overlap live UDF payload ranges. ISO-only records and payloads remain
unchanged in the planned tree (directory locations may be remastered);
UDF-only paths retain their original layout. The staged verification
checks independent path membership and type separately from the shared
namespace and retains the existing byte-level historical prefix guard.

New entries are allowed only beneath confirmed shared non-root
directories or their new descendants. Direct edits to independent
paths, ambiguous root additions, and recursive deletion of a directory
containing independent descendants on either side are rejected.
Shared subtree additions, replacements and recursive deletes still
use one atomic transaction. The expanded matrix covers MBR and GPT,
embedded and external VAT, primary ISO and Joliet, ISO-only root files
and directories, ISO-only children of shared directories, colliding
names, aliasing payload extents, repeated remastering and rollback.
Independent primary/Joliet trees that disagree with each other and
multi-extent ISO-only records remain outside this profile. The next
profile adds independent UDF-only transactions. Physical boot behavior
is not established by the image-level tests.

### Independent UDF-only transactions inside mixed MBR/GPT bridges

A pure UDF-only batch in a partially shared partitioned VAT bridge may
replace or remove existing independent entries (including an existing
private file below a shared directory), recursively remove independent
directories, or create new entries under an existing independent UDF
directory and its new descendants. Exact existing names and folded
uniqueness are required. Both ISO views must agree with the original
ISO tree, every shared regular file must have its matching physical
extent, independent UDF extents must avoid the protected ISO layout,
and shared extents must not alias independent ISO payloads. Synthetic
boot paths and shared descendants are protected.

This route appends a VAT transaction without reauthoring ISO volume
descriptors, directory records or path tables. The existing MBR and
GPT growth checks, byte-exact historical guard, strict VAT planner and
readback remain mandatory. Mixed shared/private batches and ambiguous
new root paths remain unsupported; new entries below shared directories
retain the shared-tree policy. The original disjoint-namespace route
is unchanged. Regression tests exercise repeated private replacement
including zero length, creation, recursive deletion with overlapping
selections, subsequent shared remastering, invalid paths, aliases,
staged cancellation and byte-identical optical metadata across the
MBR/GPT, embedded/external VAT and ISO/Joliet fixture matrix.

### Fixed-length independent ISO-only payloads in mixed VAT bridges

A pure batch of existing nonempty regular ISO-only files may be
replaced at exactly their original lengths, provided each is a unique,
single physical extent wholly before the primary UDF anchor at sector
256. Primary ISO and Joliet must independently agree on the selected
extent and namespace. No shared UDF file, directory, EFI partition,
boot resource, path table, VRS descriptor, or other file may overlap
a selected payload. The strict VAT parser provides a read-only proof
of the backing partition, descriptor sequences and current mapping
before and after staging. No VAT session is appended, no partition is
resized, and no UDF metadata or historical VAT payload is overwritten.
The transaction verifies every byte outside the selected payloads
and independently reads back the replacement sources before commit.

This is deliberately a restricted fixed-length profile, not an
ISO-only remasterer. Creation, deletion, resizing, payloads at or
after the primary UDF anchor, mixed independent/shared batches and
unsupported VAT or hybrid geometry remain outside this profile.
Regression tests exercise MBR/GPT, primary/Joliet, embedded/external
VAT, exact byte preservation, repeated shared remastering after an
ISO-only patch, cancellation and protected extent rejection. Physical
boot and Total Commander host behavior require separate verification.

### ISO-only subtree removal in mixed sequential MBR/GPT bridges

A pure removal batch may unlink existing independent ISO-only regular
files or recursively remove independent ISO-only directories. A shared
directory is not an independent target, even when it contains private
ISO children. Each explicit removal must exist, and overlapping parent
and child selections are coalesced after checking every selected path.
The input namespace and physical shared extents must meet the existing
partial VAT remaster profile. Any shared UDF descendant, alias of live
UDF data, or protected boot/partition target is rejected.

A VAT-only remaster contract passes zero UDF changes to the strict
sequential writer and reserves space for the new ISO/Joliet directories
and path tables. All UDF file layouts and virtual-to-physical mappings
remain unchanged; the new VAT ICB records the previous VAT. Historical
sectors and removed payload bytes remain intact, with the established
exceptions for relocated GPT/MBR metadata and planned ISO descriptor
fields. This is logical removal, not secure erasure or space reclamation.
The staged ISO namespace, both path-table orders, VAT layouts and
historical byte ranges are independently validated before commit.
The contract is rejected by the Type-1 writer.

The regression matrix adds nested/overlapping ISO-only removals,
removal under a shared directory, cancellation after append, ambiguous
mixed batches, aliases, unchanged VAT mappings, and a subsequent shared
append. The next profile extends this remaster to independent payload
replacement. ISO-only creation, mixed ISO-only/UDF/shared mutation
batches and unsupported map families remain outside the profile.

### Independent ISO-only payload resizing in sequential MBR/GPT bridges

Existing independent regular ISO-only files may also be replaced by
nonempty files of different lengths. A pure ISO-only batch may combine
these replacements with the existing ISO-only deletion profile.
The fixed-size pre-anchor route remains unchanged; a replacement of
a previously appended ISO-only payload uses the append route even
if its size is unchanged. The ISO coordinator reserves complete
payload sectors before the directory and path-table sectors within
the existing unmapped VAT reservation. No UDF file entry or virtual
mapping is created for an ISO-only file. Each payload is streamed into
verified zero-filled sectors, with zero padding in its final sector;
its planned ISO and Joliet records point to the new physical extent.
The final readback independently compares replacement data and padding
with the source files, in addition to the existing metadata, namespace,
partition-envelope and historical-byte checks.

The combined independent payload and ISO metadata reservation is
limited to 32768 optical blocks (64 MiB) and the remaining recorded
capacity of the backing partition. Empty replacement files, new
ISO-only names, mixed shared/private operations, and unsupported
geometry remain outside this profile. No original payload sector is
reclaimed or overwritten by this append operation. Regression tests
cover growth, shrinkage, a second equal-size replacement of appended
data, multiple independent replacements in one batch, unchanged VAT
mapping, capacity and budget failure, conflicting operations, and
cancellation, using both MBR/GPT and ISO/Joliet with embedded or external
VAT. These are image-level tests, not physical boot validation.

### Independent ISO-only file and directory creation

The sequential MBR/GPT remaster can also create nonempty files and
directories below an existing directory proven to be ISO-only in the
original namespace. Newly requested nested directories must have an
explicitly requested or existing parent. A pure ISO-only batch can
combine creation, replacement and recursive removal. Parent and child
selections are checked for conflicts before mutation; case-folded name
collisions, missing parents, shared or UDF-only targets, new root names
and descendants of deleted directories are rejected or routed through
the existing shared/UDF-only policy as appropriate. New files occupy
fresh unmapped reservation sectors and receive independently verified
primary and Joliet directory records. No UDF objects or virtual
mappings are created. The combined 64 MiB reservation limit and all
existing staged readback, partition and rollback checks remain.
Regression coverage adds nested creation, empty directories,
out-of-order parent selections, subsequent private edits, cancellation,
mixed-operation rejection and recursive deletion of newly created
ISO-only subtrees. Zero-length payloads and larger reservations remain
outside this profile.

### Streamed independent ISO-only payload reservations and empty files

The independent ISO-only remaster separates its data-sector count
from the directory and path-table reservation. The 32768-block
(64 MiB) metadata budget remains; independent payloads are instead
bounded by the remaining backing-partition capacity, the optical
block address space, and the single ISO extent length field
(0xffffffff bytes per file). Multi-extent ISO-only authoring above
that individual file limit remains unsupported.

The VAT append plan records the reservation as a 64-bit physical
range, not a full-size in-memory zero buffer. Staging and zero
readback use bounded chunks. The ISO coordinator streams replacement
and new file data, verifies each destination is zero-filled before
writing, and independently reads back file data and sector padding.
The subsequent VAT validation still checks all appended metadata
outside the explicit reservation and all historical protected bytes.
The Type-1 writer rejects this VAT-only payload contract.

Independent ISO-only files can now be empty, whether newly created,
truncated to zero, or replaced while empty. Their directory record
has a valid LBA and a zero length, allocating no data sectors.
The pre-anchor equal-size patch route remains restricted to nonempty
payloads; zero-length operations use the remaster route. Regression
cases cover empty creation, truncation, repeated empty replacement,
refilling a formerly empty file, insufficient partition capacity,
and >64 MiB payloads in MBR and GPT variants with preserved VAT maps.
Physical boot and host behavior remain separately unverified.

### Independent ISO Level-3 multi-extent files in mixed VAT bridges

The independent ISO-only append remaster supports files larger than
one 32-bit ISO record length. It plans block-aligned nonfinal sections
(up to 0xfffff800 bytes each) and a final section before computing
directory sizes, and assigns their physical addresses inside the
unmapped ISO reservation. Both primary ISO and Joliet serialize
consecutive records with the continuation flag set on nonfinal
sections only. Data and padding are streamed and read back under the
existing VAT-only contract.

Existing independent ISO-only chains, including noncontiguous sections,
retain their original raw continuation records in each view when
unrelated files are edited. Independent namespace checks compare every
section against the public reader; overlapping sections and aliases
of live UDF payloads are rejected. Replacement may shrink a chain to
one record, and recursive removal may unlink the entire chain. The next profile extends multi-extent support to shared VAT files. Existing
capacity, address-space, metadata budget, boot and partition protection
and historical byte checks remain mandatory.

The small regression matrix covers fragmented input chains, subsequent
shared and independent transactions, chain replacement, mismatched
Joliet records and later-section aliases. Separate Linux jobs exercise
a real payload exceeding 4 GiB in MBR and GPT sequential VAT bridges,
including primary and Joliet section records, independent xorriso
SHA-256 extraction, preserved UDF files and VAT mappings, subsequent
private-UDF replacement and ISO-only shrink or deletion. Physical boot
and Total Commander host behavior still require separate validation.

### Shared ISO/UDF Level-3 payloads in sequential VAT bridges

The full sequential VAT tree remaster can create and replace nonempty
shared files exceeding 4 GiB. The UDF writer allocates and streams the
data once using its existing bounded long_ad chain. The ISO/Joliet
planner sizes its directory records in advance and maps consecutive
Level-3 records onto the same physical data, not a second copy.
Different ISO and UDF allocation boundaries are valid when the entire
nonempty logical payload maps to the same ordered physical byte runs.
Existing fragmented runs can be preserved, replaced or unlinked;
new shared allocations still use contiguous append storage. Sparse,
inline, overlapping or inconsistently ordered mappings are rejected.
Existing shared Level-3 raw continuation records remain
unchanged for unrelated edits. Later replacements may shrink the
chain or delete it from both views. The original-record coordinator
and non-VAT Type-1 path retain their single-record bounds.

The fixture matrix includes a shared two-section ISO chain backed by
one contiguous UDF allocation and rejects conflicting physical
mappings. Dedicated >4 GiB MBR/GPT jobs cover both independent and
shared Level-3 authoring, primary/Joliet section equality, SHA-256
readback through xorriso and the UDF extractor, subsequent UDF-only
replacement, shared shrink/delete, unchanged historical payloads
and partition geometry. The Windows ASan test budget for the expanded
UDF regression matrix is 600 seconds rather than the job default
180 seconds; no sanitizer checks or test cases are disabled.

This profile requires the existing write-once VAT contract, nonempty
shared payloads, remaining partition capacity and bounded UDF FE
long_ad capacity. New shared allocations remain contiguous. Existing
fragmented mappings are supported by the full sequential tree remaster
only when each optical view and UDF independently prove the complete
same logical byte mapping. The original-record coordinator and Type-1
writer retain their narrower bounds. Sparable and metadata partitions
and physical boot validation remain separate.

### Mixed ISO-only, UDF-only and shared VAT transactions

For the supported sequential MBR/GPT profiles, one batch may now
contain operations in more than one namespace. Existing paths are
classified from the original ISO and UDF namespaces. New paths inherit
their scope from an existing directory or explicitly created parents
in the same batch; an unassigned root name is not sufficient proof.
The full shared-mapping and independent ISO/Joliet preflight still
applies, and independent UDF payloads must avoid protected optical
and partition ranges.

The coordinator builds a separate optical mutation plan and a UDF
mutation plan. ISO-only payloads are streamed into the unmapped
reservation, shared payloads are allocated once through UDF, and
private UDF files retain their ordinary allocation policy, including
embedded data where supported. Explicit private UDF requests have
separate authorizations from shared requests. The UDF writer verifies
the exact request classifications and independently expanded deletion
set, while the ISO coordinator verifies the complete staged namespace
in both views. All source-byte, VAT-history, partition-envelope,
capacity, payload and cancellation checks remain mandatory. There is
one appended VAT session and one atomic replacement of the image.

Recursive removal still rejects a directory that would implicitly
consume descendants of another ownership scope. Duplicate names,
ambiguous new root paths, creation below deleted or missing parents,
incompatible types and inconsistent physical mappings fail closed.
This profile does not change Type-1, sparable or metadata partition
writing. The full sequential tree remaster compares existing shared
fragmented physical mappings in logical order, coalescing adjacent
ranges only; overlap, holes and different physical mappings fail
closed. New shared data remains allocated contiguously.
The fragmented regression fixtures use two physical UDF long_ad runs
and three ISO continuation records, with the second physical run
located before the first. They cover three-scope edits, private-UDF
follow-up, shared shrink, cancellation and a later-run ISO alias.

Regression coverage adds shared/private-UDF and three-scope nested
creation, mixed replacement and recursive deletion, private ISO/UDF
and ISO/shared pairs, the VAT predecessor pointing directly to the
original session, cancellation, conflicts, and independent readback
across MBR/GPT, primary/Joliet and embedded/external VAT. Previous
single-scope rejection cases are retained where the input remains
invalid; formerly valid mixed combinations are exercised positively.
Physical boot and Total Commander host testing remain separate.

### Read-only Type-1 remastering of fragmented mirrored files

For fully mirrored, read-only physical Type-1 bridges without an
allocation map, new shared files and directories can be added while
preserving existing fragmented ISO Level-3 records and UDF ShortAD
mappings. Existing regular files can also be replaced or unlinked
in a fresh optical tree remaster when fragmented shared mappings
are present.
The complete logical-to-physical mapping must agree across both
optical views and UDF, and the staged namespace and every shared
mapping are checked before commit. Original continuation records and
payload bytes are retained. New shared data remains contiguous. For read-only Type-1 remastering,
files above the 32-bit ISO record size limit use a preplanned Level-3
record chain over the contiguous logical sequence of UDF ShortADs.
Replacements regenerate all necessary optical records; removals unlink
all continuation records without reclaiming the original payload.
The Level-3 route also permits growing an existing single-record file.
The staged UDF mapping must match every planned optical section.
Dedicated MBR-create and GPT-grow >4 GiB CI cases check payload hashes
through independent xorriso extraction and the UDF reader, old extents,
small replacement/deletion, and rollback. Fragmented originals require
matching primary/Joliet names, rather than new primary-name aliases.
Recursive directory deletion, writable allocation-map and Rock Ridge
layouts retain their existing policy. The small fixture exercises
nonmonotonic physical order, different descriptor boundaries, malformed
mappings, mixed add/replace/delete, independent extraction, path
tables and staged cancellation for primary and Joliet ROMs.

### Fixed-size writable Type-1 shared deletion

For nonpartitioned, plain ISO/Joliet bridges with a validated Type-1
rewritable/overwritable bitmap or Unallocated Space Table and closed
LVID, an existing single-extent common regular file may be deleted
from both namespaces in one transaction. The sector-rounded allocation
must not overlap any other optical file, directory, boot, or descriptor
range. The strict UDF allocator independently checks FE/run ownership.
The UDF FID, FE, allocation map and LVID are updated, then ISO directory
records are compacted in their existing sectors. No new allocation
reuses the freed shared blocks during the same transaction. The former
payload bytes are retained to allow the byte-exact optical guard to run
before compaction, but are marked free for future transactions: this
is not secure erasure. The FE is cleared normally. Original PVD/SVD,
boot bytes and image size are unchanged. Bitmap/table and primary/Joliet
fixtures check alias rejection, staged cancellation, reclamation,
independent extraction and a subsequent allocation. Shared writable
creation, relocation, multi-extent unlink and partitioned variants are
not enabled by this first fixed-size profile.

### Fixed-size writable Type-1 shared creation

A nonpartitioned plain ISO/Joliet bridge with a proven identical
shared namespace and a validated writable Type-1 allocator can add
regular, nonempty shared files of at most 0xffffffff bytes in existing
ISO directories. The full original directory allocations are bounded,
checked against other optical extents, boot/path-table/VRS resources,
and independently against UDF live objects. The allocation map reserves
external file data even for small files; newly allocated ShortAD runs
must be physically contiguous. Only the affected original directory
spans are rewritten after byte-exact UDF staging protection. PVD/SVD,
path tables, unaffected directories, old payloads and physical image
size remain unchanged. Both namespaces and the final mappings are
verified before commit. Tests cover bitmap/table, primary/Joliet,
small and external data, multiple additions, directory capacity failure
and staged cancellation. The in-place route is used only while existing optical directory
capacity suffices; the fixed-size tree reservation described below
handles directory growth and F7. Split or empty namespaces and
partitioned writable shared creation retain their previous policy.

### Fixed-size writable Type-1 directory creation and optical expansion

When the common namespace already satisfies the fixed writable profile,
F7 and batches containing new directories allocate a fresh ISO/Joliet
directory tree and both path-table byte orders. An F5 batch that exceeds
an existing optical directory's capacity uses the same fresh-tree path.
The strict Type-1 allocator reserves one contiguous run within the common
PVD/SVD volume limit, excluding all original optical/boot and UDF objects,
marks those sectors allocated in the existing bitmap or tag-263 table,
updates LVID free counts, and zero-initializes them in the private stage.
The coordinator receives the exact reservation from that allocator;
no zero-sector scan or guessed address authorizes writes. The reservation
is independently checked against the persistent allocation map and every
live UDF object before and after the optical callback. Only root and path
table descriptor fields and new metadata are written; original volume
sizes, payloads, old optical directory bytes and El Torito remain intact.
Tests cover both free-space formats and optical views, nested F7/F5,
root overflow, insufficient space, persistent allocation, subsequent
F5 and staged cancellation. Superseded optical metadata is deliberately
not reclaimed, so repeated full tree remasters consume additional space.
This extension is limited to the already-proven nonpartitioned shared
namespace, available contiguous metadata capacity and portable names.

### Fixed-size writable Type-1 shared replacement

Existing nonempty common regular files with one optical record and a
complete contiguous external UDF ShortAD mapping can be relocated on
nonpartitioned writable Type-1 bitmap/table media. The same profile
can unlink other existing common regular files in one atomic batch.
The new file is allocated before any old allocation is released. Its
payload is contiguous and at most 0xffffffff bytes; the original
optical volume limits still apply. The old FE/FID and unique ID are
retained for replacement, while old uniquely owned data sectors are
released only after checking the complete recorded allocation, including
sector padding and absence of hidden excess ShortAD bytes. The old
payload bytes remain untouched (not secure erasure). LVID free space
is updated without changing file counts for replacements, and all
approved primary/Joliet record fields are retargeted after the original
optical guard passes. No freed blocks are reused in the same batch.
Tests cover growth, shrink, mixed replace/delete, alias and excess
allocation refusal, lack of capacity and staged rollback on both
bitmap/table and primary/Joliet fixtures. Equal-length existing-file
patching retains its prior route. Shared writable relocation of
fragmented ISO chains, >4 GiB, partitioned bridges, and batches also
containing new files/directories remain separate work.

### Writable Type-1 existing fragmented common files

For fully mirrored, nonpartitioned bitmap/table bridges, existing
regular-file-only batches may relocate or unlink fragmented shared
files via the fixed-size fresh optical tree reservation. Original
ISO Level-3 sections and UDF ShortADs must agree for the entire ordered
physical mapping, including nonmonotonic runs. Each original optical
section's sector-rounded extent is independently checked for aliases
and protected boot, descriptor, directory and path-table ranges.
The UDF writer requires exact recorded size, sector-aligned non-final
runs, no excess allocation and uniquely owned FE/data extents.
The existing FE/FID survives replacement; all former payload blocks
are released only after new allocation planning and their bytes remain
unchanged. A deleted FE is cleared. New replacement payloads still
require contiguous allocation and the existing 32-bit file size limit.
The regenerated optical tree removes or replaces every continuation
record and reserves its metadata through the persistent allocator.
Bitmap/table and primary/Joliet regression cases exercise two ShortADs
and three optical sections, conflicting later extents, growth/replace,
unlink, readback and staged rollback. New fragmented payload authoring,
>4 GiB writable authoring, mixed new/existing batches and partitioned
bridges remain outside this extension.

### Writable Type-1 Level-3 contiguous shared payloads

A nonpartitioned writable Type-1 bridge with an already proven mirrored
namespace can create a new shared regular file or grow an existing one
above the 32-bit ISO record size limit. The coordinator preplans the
Level-3 record chain and reserves a fresh optical tree even when the old
directory has room. The UDF allocator still requires contiguous payload
blocks, represented by legal ShortAD segments. All segments must fit the
original common optical volume, and full readback compares the logical
physical mapping. Shrinking or deleting a Level-3 file releases each
original uniquely owned run without reusing it in the same transaction.
The tag-263 parser also accepts the canonical touching free descriptors
required when a contiguous free run exceeds the 30-bit length field:
the preceding descriptor must already have maximum aligned length.
Actual overlap and noncanonical touching descriptors remain rejected.
Dedicated large-file CI cases exercise bitmap creation and table-backed
growth, independent xorriso/UDF SHA-256, fixed-size geometry, shrink or
unlink and staged cancellation. New physically fragmented allocations,
partitioned writable bridges and mixed new/existing batches remain
outside this profile.

### New fragmented writable shared payloads

A fixed writable Type-1 operation first uses the ordinary contiguous
shared authoring path. If the validated allocator actually plans
noncontiguous ShortAD runs, it raises a distinct pre-staging signal.
The ISO coordinator reparses the source and performs one bounded
fresh-tree retry, reserving up to one optical record per possible FE
ShortAD (at most 256, also bounded by the payload block count). It
never retries cancellation, I/O failures, unsupported profiles or
readback failures. The staged file's complete physical mapping defines
the real ISO Level-3 sections in logical order: adjacent runs are
coalesced, then split at legal optical record lengths. Every extent
must fit the original common optical volume, with sector-aligned
nonfinal lengths and no overlapping mappings. Directory serialization
must fit the reserved capacity; the persistent UDF map, full namespace,
boot resources and both optical views are verified before commit.
Regression fixtures force a 15-sector payload into free runs of at most
ten sectors, for creation and replacement with bitmap/table and
primary/Joliet, including cancellation and independent extraction.
The retry needs a contiguous metadata reservation even though the
file can be fragmented; its conservative directory sizing can reject
a very tight layout. Mixed new/existing batches and partitioned
writable bridges remain separate work.

### Fixed-size writable Type-1 MBR/GPT bridges

The validated fixed-size writable Type-1 profiles also accept bounded
MBR and GPT envelopes with a plain ISO/Joliet namespace. A separate
coordinator flag authorizes this path only with a validated writable
allocation map, no append-growth geometry, and the mandatory staged
optical validator. All separate MBR partitions, GPT partitions, both
GPT headers and entry arrays are excluded from payload and metadata
allocation. Existing common-file reclamation rejects even a partial
sector alias with these ranges. The original-record route independently
checks both optical views before permitting a partitioned shared edit.
After UDF staging the original optical/partition guard must pass; after
ISO coordination a second byte-exact envelope check protects the system
area and every immutable partition range. Image size, partition table
geometry, and PVD/SVD volume sizes cannot change. Tests exercise
bitmap/table and primary/Joliet on both envelopes: F5, nested F7/F5,
replacement and unlink, fragmented new files, cancellation, an ESP
advertised free in the allocation map and rejection of a partition
aliasing an existing shared file. A GPT whose data partition covers all
otherwise free blocks cannot use this profile; neither partition resizing
nor modification of independently bootable partition contents is enabled.

### Standalone writable Sparable Partition: identity-mapped objects

The first restricted Sparable writer accepts a single Type-2 Sparable
map on standalone rewritable/overwritable UDF with a validated bitmap
or Unallocated Space Table and closed LVID. Partition/map fields must
be covered by descriptor CRCs. All declared Sparing Table copies must
be valid and agree, including their generation and complete entries.
Tables and spare-pool packets must be outside the logical partition,
with unique nonoverlapping bounded physical ranges. Active original
packet addresses must be aligned and unique. Every active redirected
logical packet is excluded from allocation, even if its free bits are
set. Any live FE, FSD, bitmap, directory or ShortAD crossing a redirected
packet is rejected rather than written at its nominal physical address.
All table copies, original defective packets and active/unused spare
packets are compared byte for byte before commit. Ordinary identity-
mapped files and directories can use the established fixed-size native
allocator and replacement paths. Bitmap/table regression fixtures force
fragmented allocation around a real redirect, verify F5/F7/Delete and
replacement, cancellation, refusal when only defective packets are free,
and invalid or disagreeing tables, overlapping spare pools and live
redirected files. No Sparing Table or packet remapping is changed.
Existing regular files stored in redirected packets use the restricted
replacement profile described below. In-partition spare pools, multiple
maps, ISO/UDF Sparable bridges and metadata partitions remain read-only.

### Existing regular files in active Sparable packets

The bounded standalone Sparable profile additionally resolves regular
file FEs and individual ShortADs lying wholly within one validated
active replacement packet. Metadata, directory extents and ShortADs
crossing a remapping boundary are still rejected. The inverse mapping
of a live spare extent must be fully allocated in the logical bitmap
or table; overlapping live physical objects (including an FE's own
ShortAD) are rejected. A mapped file's FE must have its original logical
tag location and CRC-covered allocation descriptors. If any mapped live
objects exist, only existing-file replacements are allowed, within the
old allocated capacity. The writer preserves the same logical FID/ADs,
allocation map and LVID. The exact selected FE and payload write spans
are subtracted from the byte-exact spare-pool guard; every other byte
of the tables, defective packets, active and unused spare packets stays
unchanged. The staged image is independently strictly parsed and the
replacement read back before commit. Tests exercise both bitmap and
table, redirected external ShortAD and embedded FE replacements,
capacity failure, staged cancellation, logical free-bit contradiction,
remapping-boundary rejection, and refusal to allocate/unlink while a
mapped live object exists. New allocation through mapped packets and
mapped metadata/directory updates remain unsupported.

### Mapped regular-file payload allocation and reclamation

Standalone single-map Sparable volumes can now reclaim uniquely owned
regular-file FEs and ShortADs in existing active replacement packets.
Inverse physical-to-logical mapping covers the complete run, never the
original defective address. Deletion tombstones the FID and clears only
the proven FE/data ranges before returning logical blocks to the
bitmap/table and LVID; all original defective sectors, inactive spare
packets and unrelated active spare bytes remain immutable. New FE and
directory allocations remain identity-only. New regular-file payloads
first attempt an identity-only plan; if that complete dry plan fails,
a second plan may allocate free logical blocks in already validated
active spare packets. Each ShortAD stops at remapping boundaries;
physical reservations, dangling deleted FIDs and allocation-map state
are checked before committing. Mixed ordinary allocation, mapped
replacement and deletion can share one atomic transaction. Tests cover
mapped FE/data deletion, cancellation, mixed F5/F7 and replacement,
fallback creation into active spare space, deletion and reuse on both
bitmap and table media. Mapped metadata/directory allocation, in-partition spare pools, multiple
maps and ISO/UDF Sparable bridges remain outside this profile. Growth
beyond the original file allocation is described below. No Sparing
Table entries are changed or newly invented.

### Existing regular-file growth on Sparable media

When a replacement exceeds its old embedded or external allocation,
the standalone Sparable writer uses the atomic batch allocator. Other
existing replacements that still fit retain their bounded in-place route.
The growing file keeps its original FE, FID, logical tag location and
unique ID. New ShortAD runs are fully planned before any old allocation
is released, using identity sectors first and validated active spare
packets when needed. A redirected retained FE is authorized separately
from the former payload: only its exact sector, newly allocated runs and
uniquely owned old runs may change. Former data is cleared and its logical
blocks returned to the existing bitmap/table and LVID; file counts do not
change on replacement. The same transaction can include ordinary mkdir,
file creation and unlink. Regression cases force growth of an external
mapped file and a mapped embedded FE into active spare space, verify
old/new extent bytes, exact free counts, logical tags, unique IDs, mixed
mkdir, subsequent deletion, insufficient capacity and staged rollback.
Existing single-ShortAD directories are described below. New packet
remapping, multiple-map bridges and mapped volume metadata remain unsupported.

### Existing mapped directory objects

An existing embedded directory FE or a contiguous external directory
ShortAD may reside in a validated active spare packet. The strict
parser verifies logical FE/FID tag locations, CRC coverage and unique
physical ownership. Add, mkdir and unlink authorize only the exact
retained FE and its existing data run. If the directory outgrows its
allocation, a new identity-only run is reserved before releasing the
old one; FIDs are retagged and the old external spare blocks are
scrubbed and returned to the allocator. Nominal defective sectors,
sparing tables, inactive spare packets and neighboring sectors are
unchanged. The original identity-only allocation restriction is
extended by the fallback below. Multi-extent directories and mapped
volume descriptors remain outside this profile.

### New namespace allocation in active Sparable packets

The standalone single-map batch writer can now create regular-file FEs,
directory FEs and contiguous directory ShortAD runs in already active
replacement packets when no suitable identity run is available. Each
allocation must fit entirely within one packet, have free logical
bitmap/table entries, exclude dangling deleted ICBs and have no live
physical overlap. Logical FID and AD addresses are retained; staged
writes use explicitly resolved physical addresses. Newly reserved mapped
ranges are authorized once, including a newly created embedded directory
FE that is subsequently populated in the same batch. Old directory
runs are independently checked free after relocation. Tests cover
mapped-only F5/F7, staged cancellation, a fully occupied packet with
external directory data, full-capacity refusal, tombstone-slot reuse,
deletion and exact reclamation with both bitmap and table allocators.
No new sparing entries, inactive-packet allocation, multi-extent
directories, mapped volume descriptors, or ISO/UDF bridges are enabled.


### Multi-extent directories on standalone Sparable media

The batch writer allocates multiple ShortAD runs for directory data when
necessary. Intermediate runs must be fully recorded and sector-aligned;
the final run may end within a sector. Total allocation remains bounded
by 8 MiB and the available FE descriptor slots. FIDs are parsed, retagged,
updated and reused by logical stream offset, even across physical runs.
Growth reserves the complete new stream before releasing old runs.
Tests cover both allocators, two active replacement packets, cross-run
FID deletion and reuse, cancellation, malformed intermediate lengths
and complete reclamation. Non-Sparable multi-extent directories,
mapped volume descriptors and bridge editing remain unsupported.


### Fixed-size split ISO/UDF Sparable bridges

For a nonpartitioned, plain ISO/Joliet bridge with bounded El Torito
resources and demonstrably independent UDF paths, the Sparable writer
can edit UDF-private files and directories. Both ISO views are inspected
before allocation. All ISO and boot ranges are protected in physical
coordinates, including ISO-owned blocks outside the nominal partition
that intersect an active spare packet. The strict UDF allocator excludes
these blocks for both namespace and payload allocation. A separate
byte-exact guard verifies the full optical envelope before commit. The
legacy same-length shortcut is bypassed on all Sparable bridges so that
Sparing Tables and FE ownership are checked. Tests exercise mapped-only
allocation, cancellation, deletion, exact free counts, independent ISO
payload protection and differently named aliases. Shared-path edits,
partition-bearing bridges, Rock Ridge and multiple map families remain
outside this initial profile.


### Existing shared files in fixed-size Sparable bridges

Plain nonpartitioned Sparable bridges can additionally relocate or unlink
existing shared regular files when the original ISO/UDF extent mappings
agree, both ISO views describe the same paths and no unrelated optical
resource aliases the allocation. This uses the existing-record coordinator,
not a general tree rebuild. The retained mapped FE is separately authorized;
old shared payload bytes remain intact while their UDF blocks are reclaimed.
New data must fit an ISO-compatible contiguous physical extent. Optical
record updates cannot intersect any spare packet, nominal defective packet
or sparing table. The old optical envelope is verified before the approved
record patch; the sparing guard and strict UDF parser run again afterwards.
Tests cover mapped FE and payload replacement, both namespaces, deletion,
free-space counts and staged rollback for both allocators. Shared additions,
fragmented optical record reauthoring and mixed private/shared transactions
remain unsupported in this profile.


### Shared creation in fully mirrored fixed-size Sparable bridges

New regular files and directories can be added to both optical and UDF
namespaces when the original trees and all shared payload mappings agree.
The existing fixed-size mirrored planner handles ISO directory records,
path tables and volume descriptor fields. New ISO metadata is reserved
only in ordinary identity-mapped sectors within the optical volume;
new UDF FEs and contiguous file payloads may use active spare packets.
The source ISO envelope must remain byte-identical before the callback,
and the final strict UDF parse validates the new ISO reservation. A
Sparable bridge with a fully mirrored namespace cannot silently fall
back to private UDF creation if the shared planner rejects the edit.
Tests cover in-place F5, F7 with a relocated optical tree, nested F5,
insufficient ordinary metadata capacity and staged cancellation, for
both bitmap and table allocators. Fragmented shared payload authoring,
mixed shared/private requests and shared directory deletion remain
unsupported by this initial Sparable bridge profile.


### Fragmented shared payloads in fixed-size Sparable bridges

A fully mirrored nonpartitioned Sparable bridge can also author ISO
Level-3 continuation records for noncontiguous shared file data. If an
ordinary coordinated allocation cannot supply contiguous physical bytes,
the allocator signals before creating any staged image. The source is
reparsed once, and the fixed optical-tree planner reserves enough records
for the bounded UDF ShortAD chain. Only ordinary identity sectors may be
reserved for ISO metadata. Existing multi-extent shared regular files
use the mirrored fixed-tree route for replacement and deletion; retained
mapped FEs and released allocations remain under the sparing guard.
The full logical-to-physical mapping must agree across ISO and UDF, and
both optical views and the final UDF allocator are revalidated. Tests
exercise two active spare packets, actual continuation flags and offsets,
replacement, deletion, protected old payload bytes, exact free-space
counts, insufficient ordinary metadata space and staged rollback for
bitmap and table media. Fragmentation retry is limited to fully mirrored
namespaces; it never retries validation failures or cancellation. Shared
directory deletion, mixed scopes, partitioned and Rock Ridge bridges
remain outside this profile.


### Shared empty-directory deletion on mirrored Sparable bridges

Originally empty directories can be removed from both namespaces in a
fixed-size transaction. The optical planner verifies the exact directory
path and both views, and reserves a new identity-mapped directory tree
and path tables. The strict UDF planner separately checks that the target
is empty, uniquely owned, and does not overlap the old ISO/boot envelope.
The UDF FE and any directory data runs are reclaimed; the old optical
directory and path-table bytes remain unchanged. The request type is
normalized from the validated optical tree when a Delete lacks a directory
bit. Tests cover mapped directory FE reclamation, nonempty refusal,
insufficient identity metadata space, rollback, path tables and free-space
accounting for bitmap and table media. Recursive deletion and batches
mixing directory and regular-file mutations remain unsupported.


### Recursive mirrored Sparable subtree deletion

Delete-only requests selecting a directory now expand to its complete
mirrored subtree, with exact UDF paths, type and independent optical
view validation. Explicitly selected descendants are deduplicated; case
collisions, mixed add/replace operations and incomplete descendants are
refused. The optical planner verifies full deletion coverage and removes
children before parents. The strict UDF allocator separately verifies
coverage, unique ownership and protected physical ranges for every FE
and run. FIDs inside a reclaimed parent are not rewritten or authorized
a second time; only links in surviving parents are tombstoned. Old
shared payload bytes and optical metadata remain intact. Tests cover
nested mapped directories, duplicate selection through a parent,
rollback, exact reclamation and independent ISO/UDF readback for both
allocators. Mixed addition/replacement/deletion and split-namespace
subtree edits remain outside this profile.


### Mixed mirrored shared-file transactions on Sparable bridges

A fully mirrored Sparable image may combine new regular files and new
directories with replacement and deletion of existing shared regular
files. Mixed requests use one bounded fixed-size optical tree reservation
and one UDF allocator transaction, with all destination allocations made
before reclamation. Existing shared payload bytes and old optical metadata
remain protected; the final ISO and UDF mappings and free counts must agree.
Duplicate paths, split namespace requests, and directory subtree deletion
mixed with add/replace operations are still refused. Tests exercise adding
a sibling while deleting a file in the same directory, replacement of a
mapped FE, a new directory and child, cancellation, both allocator types,
exact accounting and complete readback.


### Fixed-size MBR/GPT Sparable bridges

The validated fixed-size Sparable bridge routes now accept bounded MBR
and 512-byte-sector GPT envelopes. Both GPT headers and entry arrays,
the system area, every separately addressed MBR/GPT partition and the
El Torito resources are protected in physical coordinates, including
partial-sector partition intersections with active spare packets.
The allocator excludes protected sectors for new FEs, payload and ISO
metadata. Shared-file reclamation must also exclude protected partition
payloads. No partition resize, growth, backup GPT relocation or new
sparing map is authorized. The fixed-size partition envelope is checked
again after optical coordination. Tests cover private and mirrored edits,
mapped free-space exclusion, staged cancellation, exact accounting,
partition aliases, and corrupt backup GPT refusal with both allocators.


### Independent UDF editing in single-view RRIP Sparable bridges

A bounded ISO primary tree with recognized Rock Ridge, zero SUSP skip,
no Joliet or multi-extent optical records, and a demonstrably separate
UDF namespace can use the existing fixed-size Sparable allocator. The
raw ISO alias paths and RRIP NM paths are both protected, along with all
optical records, path tables, CE continuation ranges, boot and partition
resources. Shared names and ancestor/descendant collisions are refused.
Unknown SUSP signatures, relocation, special-file extensions and other
unsupported geometry do not enter this route. After strict UDF staging,
the unchanged optical envelope and independent RRIP names, attributes,
timestamps and extent mappings are revalidated before atomic commit.
Tests cover a CE continuation inside a free active spare sector, private
F5/F7/Delete, cancellation, alias collisions, unknown CE extensions and
both allocator kinds on plain and fixed-size MBR media. Optical RRIP
metadata mutation, shared RRIP files and simultaneous Joliet remain
outside this initial profile.


### Independent RRIP + Joliet + UDF Sparable bridges

The private RRIP allocator also accepts a bounded supplementary Joliet
view. An explicit literal-namespace reader bypasses the default RRIP
preference, and a failed supplementary parse cannot fall back to the
primary tree. Raw primary aliases, Rock Ridge names and actual Joliet
names are independently snapshotted and protected. The raw primary and
supplementary directory extents, all data extents and SUSP CE spans
remain immutable, including any Joliet-only spare-pool allocations.
The final stage must match all three optical snapshots (names, attributes,
timestamps, sizes and extents). Tests cover matching plain views and
independent MBR/GPT views, mapped Joliet metadata and payload exclusion,
name collisions, cancellation, reclamation and malformed Joliet refusal
with both allocators. Nonpartitioned unpaired optical trees, unsupported
SUSP extensions, and edits to shared RRIP records remain unsupported.


### Equal-length shared RRIP payload replacement

The recognized RRIP Sparable bridge profile now permits an existing,
nonembedded, single-extent shared UDF regular file to be replaced at
exactly its original size. The RRIP name must match the UDF path and
each optical namespace (literal primary, RRIP and Joliet if present)
must independently reference exactly one identical physical extent.
Sector-rounded overlap checks exclude directory blocks, CE and path
metadata, El Torito, MBR/GPT and every other optical file. Only the
exact recorded payload is removed from the immutable byte guard. The
strict Sparable writer still verifies unique UDF ownership, the map,
allocator, FE and replacement bytes; no allocation or optical record
changes are authorized. The staged optical envelope and all snapshots
are independently checked. Tests cover plain and MBR/GPT images,
shared RRIP and Joliet aliases, protected partition overlap, repeated
physical aliases, cancellation and size-changing/deletion refusal.
RRIP directory reauthoring, size changes and mixed private/shared
operations remain unsupported.


### Single-record shared RRIP resizing

Primary-only recognized RRIP Sparable bridges can resize existing
shared regular files using the fixed-size shared UDF allocator. The
original physical payload must have exactly one matching primary
record and one matching RRIP path, with no overlap of unrelated
optical or partition data. The old payload stays intact while new
contiguous blocks are allocated and the UDF FE is updated. The optical
coordinator patches only both-endian extent and data-length fields.
Before and after the callback, the optical guard checks all protected
bytes (excluding only the approved record fields after the callback);
independent RRIP and primary snapshots must match the new mapping and
unchanged metadata. Tests exercise growth, shrink, cancellation,
protected old payloads, exact free counts and capacity refusal on plain,
MBR and GPT media. Resizing with Joliet, fragmented RRIP payloads,
shared deletion and optical directory creation remain unsupported.


### Independent RRIP and Joliet record resizing

The fixed-size RRIP resize route additionally supports supplementary
Joliet records when every original namespace references one exact shared
extent. The literal supplementary tree is retained even for partitioned
RRIP hybrids whose optical names do not pair. Both original record
locations, both-endian fields and sector-rounded payload exclusivity are
validated independently. The staged UDF allocation is contiguous and
within both declared volume limits. Exactly 16 bytes per approved record
may change; all other optical and partition bytes are protected and all
three namespace snapshots are checked. The strict UDF sparing guard
continues to prohibit optical metadata writes into spare resources.
Tests cover ordinary primary and Joliet record sectors, different names,
independent supplementary payloads, mapped supplementary record refusal,
ambiguous aliases, free counts and rollback on plain and MBR/GPT images.
No shared RRIP creation, deletion or multi-extent authoring is enabled.


### Shared RRIP regular-file deletion

A delete-only request may unlink existing regular files with one exact
external UDF allocation and one matching record in each optical view.
The original primary and supplementary directory sectors must have
unique directory ownership, valid record boundaries and zero padding.
Each sector is compacted locally, with independent exact-byte readback;
no parent directory, path-table or volume geometry changes. Unrelated
RRIP records, CE bytes, old shared payload and all partition/boot data
stay protected. The strict UDF allocator releases the old FE and data
allocation and revalidates the final image. Optical snapshots must lose
exactly the selected paths and preserve all other entries. RRIP hardlinks,
shared directory deletion, mixed mutations and optical sectors inside
sparing resources are refused. Tests cover single-view and RRIP/Joliet
plain, MBR and GPT deletion, rollback, exact compaction, allocation counts
and mapped supplementary record refusal.

### Mixed equal-length shared and private RRIP replacements

A fixed-size Sparable RRIP bridge can replace existing shared regular
files and independent UDF regular files together when every replacement
has its original length. Each private path must have no optical name
or subtree collision, and its physical extents must not intersect the
original optical protection, including the shared payloads selected
for replacement. The strict UDF writer checks unique file ownership,
descriptor and payload ranges, and replacement contents. The existing
optical guard and independent primary/RRIP/Joliet snapshots still
apply; only validated shared payload ranges become writable.
No creation, deletion or size-changing mixed operation is authorized.
Regression tests cover both input orders, cancellation and rejected
mixed mutations for primary-only, Joliet, MBR and GPT fixtures with
both allocator kinds.

### Mixed shared in-place and private growth

The preceding equal-length profile is extended to allow a bounded
existing UDF-private file to change length while shared RRIP files
keep their original physical mapping and size. Growth beyond the
private FE capacity uses the existing strict Sparable batch allocator.
The optical validator independently reparses the staged UDF namespace
and confirms every in-place shared target still has its original single
external extent. Tests exercise embedded-to-external growth, both input
orders, exact free-block accounting, capacity refusal and cancellation.
The original optical protection is still checked before any exemption.
Coordinated shared relocation, new paths and deletion remain excluded
from this mixed profile.

### Mixed shared in-place and independent UDF creation/deletion

The fixed-size Sparable RRIP in-place profile additionally permits
reclaiming an existing independent UDF regular file and creating a
regular file or an empty directory under an already existing private
UDF directory. New root paths and missing parents remain ambiguous
and are rejected. Private directory deletion and mixed operations
involving optical record relocation or removal are not authorized.
The original optical guards remain mandatory; only the selected
shared payloads are excluded. The strict UDF batch planner checks
unique ownership, free-space accounting, parent FIDs and file readback,
and the final validator proves the shared physical mappings unchanged.
Tests cover embedded and external private reclamation, independent
creation, exact accounting, cancellation and refusal of ambiguous
paths across both allocator kinds and the existing optical envelopes.

### Empty private directory reclamation during RRIP replacement

The same in-place mixed profile permits explicit deletion of an
already empty independent UDF directory. The original directory
must have no descendants, including case-insensitive aliases, and
no requested child mutation may be present in the batch. The strict
UDF planner validates and reclaims the directory's own allocation;
the shared file keeps its physical extent and every optical directory
record is preserved. Regression coverage includes exact free-block
accounting, cancellation, nonempty directory and pending-child
rejection, and preservation of unrelated private files. Shared
optical directory deletion is not enabled by this extension.

### Initial shared RRIP root file authoring

A completely mirrored flat Sparable bridge can add one nonempty
single-record regular file at the root. Every original RRIP, literal
primary and optional Joliet file must match exactly one UDF extent.
Only one existing directory sector per view may be repacked, with
original records preserved in identifier order and all unused bytes
validated as zero. The new primary record includes PX/NM metadata;
the supplementary record is authored independently. The strict UDF
coordinator allocates external contiguous data and validates the
source stream. Optical validation checks the original envelope before
patching, exact directory-sector readback, all old namespace entries,
the new physical mapping, and the byte-exact protected envelope.
No new directory or split-namespace root authoring is enabled.
Fixtures cover primary-only and Joliet roots, MBR/GPT, both allocators,
cancellation and allocation refusal.

### Shared RRIP root batch authoring

The one-sector-per-view root profile accepts multiple new nonempty
regular files in a single transaction. Names and literal optical aliases
are reserved case-insensitively across the whole batch. Aggregate record
capacity is checked before staging. The original records and new records
are sorted by each view's literal identifier, retaining the two original
dot records. Independent final validation checks every new contiguous
mapping, rejects overlap with original optical data or another new
payload, and proves exact namespace coverage in all optical views.
Tests exercise reverse input order, allocation counts, duplicate names,
aggregate capacity refusal and cancellation. Nested shared directories
and root sectors needing expansion remain outside this profile.

### Shared RRIP additions under existing mirrored directories

The fixed-sector batch authoring profile now supports root and nested
file additions in the same transaction, provided all original
directories have exactly matching paths in UDF and each literal optical
namespace. File aliases may differ but must map uniquely to the same
UDF extent under the same parent. Every touched existing optical
directory occupies one sector with proven exclusive ownership. New
record capacity is calculated separately for each directory and view;
the existing directory topology, dot records and path tables remain
unchanged. Tests include a mixed root/nested batch, independent
readback, rollback and free-space accounting. Newly created shared
directories and differing directory aliases are not enabled.

### Shared RRIP root directory creation (F7)

The initial topology-changing Sparable profile creates one empty root
directory in a flat, completely mirrored RRIP/ISO9660/UDF namespace,
with optional Joliet. The new directory uses identical literal names
in each view. A fixed UDF allocator reservation provides one new optical
directory sector and two path table sectors per optical view, separate
from the UDF directory FE. Original root-only path tables (when present)
must match their respective roots. The old tables stay protected; only
the new table size/location fields and the existing root directory
sectors may change. Inline root PX link counts are increased from two
to three; unsupported serial/continuation forms are refused. The
transaction verifies every authorized sector, the descriptor changes,
all original optical entries and the new directory, then reparses the
strict UDF allocation map before commit. Tests cover both allocator
kinds, optional Joliet, MBR/GPT, cancellation, malformed path tables,
insufficient unmapped space and a subsequent nested F5 operation.

### Nested shared RRIP F7 beneath a mirrored leaf

The single-directory creation profile now permits an existing shared
parent below the root, including a parent with regular files. Existing
directories must have identical literal paths in all views and the
selected parent must have no subdirectories. This bounds PX changes
to its dot record and its incoming primary directory record; its
grandparent's link count and the selected parent's dot-dot record
remain unchanged. Original path tables are compared in full with
canonical breadth-first directory order. New tables retain original
LBAs and assign the new child its correct parent number. Each table
must fit in one sector. The previous path tables remain allocated and
protected; reclaiming their blocks is not part of this profile.
Regression coverage checks nested creation, both endian tables,
inline PX link counts, exact old table preservation, cancellation,
allocation accounting, and refusal of a parent with existing subdirs.

### Shared sibling directory batches under existing parents

The bounded topology writer now accepts multiple new empty directories
under one established shared parent, including a parent with existing
subdirectories. Each view reserves one optical sector per new directory
and two fresh path table sectors. Existing primary children have their
dot-dot reference to the parent validated and their inline PX link count
updated alongside the parent's own dot and incoming directory record.
New sibling records retain canonical identifier order independent of
request order. Old path tables remain allocated and unchanged. Existing
children and the incoming parent record must fit the validated single
sector edit profile; continuation PX and incompatible serial forms
remain refused. Regression cases cover a two-sibling batch beneath a
non-leaf parent, cancellation, physical preservation, exact allocation
counts and both endian tables. Batches spanning different parents or
creating descendants of newly created directories remain outside this
topology profile.

### Shared F7 across multiple established parents

The sibling-directory batch profile now also accepts multiple
existing mirrored parents, including an ancestor and its existing
child in the same transaction. Each affected optical sector is
planned once by literal parent path and view; separate updates to
its incoming records, dot records, and dot-dot records are composed
in that single planned image. The allocator reserves one sector
per new directory per view and only one new pair of path tables
per view. Parent numbers are recomputed in breadth-first identifier
order even when an added directory sorts before an existing parent.
The original tables and protected envelope remain unchanged.
Regression coverage includes an overlapping root/nested batch,
both byte orders, PX counts, allocation accounting and cancellation.
New directories must still have existing parents at preflight;
creating an entirely new subtree within one batch is not enabled.

### Shared RRIP subtree creation with files

Explicit new directory entries may now establish parents for other
directories and regular files in the same batch, including reverse
input order. New directory names must have identical literal names
in each view. The planner reserves one sector per new optical
directory per view and one new pair of path tables per view; only
regular files request external shared payload allocation. New
directories are sized before staging, and all their physical LBAs
are assigned before any dot, dot-dot or child record is serialized.
PX counts include direct new subdirectories. The final stage verifies
that reserved metadata cannot intersect new payloads, all namespaces
match the plan, and the original optical envelope remains unchanged.
Tests cover a three-level subtree with files, both allocator kinds,
optional Joliet and MBR/GPT, free-block accounting, cancellation and
directory-capacity refusal. Directory and path table sectors still
have a one-sector capacity limit; this is not a general remasterer.

### Multi-sector newly authored RRIP directories

The subtree creation profile now packs new directories into as many
as sixteen logical sectors per view. A directory record never crosses
a sector boundary; unused tails and final padding are zero-filled.
Preflight computes independent primary and Joliet sizes, and the
fixed UDF reservation includes every directory sector plus the two
single-sector path tables per view. All directory LBAs and lengths
are assigned before final serialization. Staged directory sizes must
match the plan, and every reserved sector receives exact readback
verification. Regression coverage uses long names to span sectors in
both optical views, checks record boundaries and allocation counts,
and exercises cancellation and insufficient-space rollback.
Existing optical directory extents remain fixed; expansion of an
already existing full directory and multi-sector path tables are
not authorized by this extension.

### Multi-sector RRIP/Joliet path tables

The fixed subtree profile accepts contiguous little- and big-endian
path tables spanning up to 32 sectors per optical view. Entries are
serialized as a continuous byte stream, with no directory-record
sector-boundary padding between entries. The independently computed
primary and Joliet table lengths determine the exact reservation
for both copies and their descriptor pointers. Original mandatory
and optional copies are compared in full against the canonical
directory tree and checked against their own declared volume limit.
Every staged table sector (including zero-filled final padding) is
verified by readback. Tests cover long sibling identifiers causing
both views to cross a sector boundary, independent byte-order
parsing and parent numbering, exact allocation accounting, a second
edit using multi-sector originals, rejection of corruption beyond the
first sector and cancellation. Existing optical directory expansion
and reclaiming obsolete optical metadata are still outside this
profile.

### Editing existing multi-sector RRIP directories in place

Existing optical directories may occupy up to sixteen aligned sectors,
provided their complete extent is uniquely owned and disjoint from
protected metadata and file payloads. Each sector is parsed separately;
records may not cross sector boundaries and unused tails must be zero.
For F5/F7 additions, the existing and new records are sorted and packed
within the original extent with zero padding. Capacity is checked before
UDF staging. For a directory whose records only need PX changes, original
record offsets and padding are retained. The complete old extent is
compared before writing, and the staged extent is verified by exact
readback. New child dot-dot records carry the actual parent extent size.
Tests cover existing wide directory additions, malformed padding,
cancellation and a wide parent F7 including its existing children's
PX counts. Growing or relocating an existing directory beyond its
allocated extent remains unsupported.

### Independently sized optical directory pairing

A plain RRIP/UDF bridge with Joliet can have different sector counts
for the same directory in its primary and supplementary views. The
bridge reader accepts unequal directory lengths only when their
literal names agree exactly. If more than one sibling candidate
exists, an exact literal name must be unique before it is preferred.
Regular file size and extent equality, recursive tree checks and
the independent optical namespace validators are unchanged. The
multi-sector path-table regression now explicitly verifies a
four-sector primary directory paired with its three-sector Joliet
directory, and rejects an unmatched literal supplementary name
without altering the image.


### RRIP directory relocation, mixed Level-3 changes and reuse

Later development commits extend the bounded mirrored Sparable RRIP profile:

- Relocate a validated existing optical directory when its records outgrow
  the old extent, including root and populated directory cases. Reserve new
  metadata before payload allocation, update child backlinks and verify the
  independently computed primary/Joliet directory and path-table mappings.
- Coordinate shared regular-file replacements/deletions, F5 additions, F7
  directories and recursive mirrored subtree removal in one transaction
  when the exact original namespace and all requested changes are proven.
- Create, replace and remove Level-3 record chains whose fragmented physical
  sections match the UDF payload; reject aliasing of protected partition
  ranges. Fixed-size plain/MBR/GPT fixtures exercise both bitmap and table
  allocators and optional Joliet.
- During repeated regular-file Level-3 edits, reuse existing validated
  optical path tables only when no directory topology or extent changes
  and the metadata writes cannot alias UDF objects. Reclaim retired shared
  payload capacity for later transactions without rewriting protected old
  sectors in the current transaction. Retain the old path tables and
  descriptors byte-for-byte in the reuse regression.

Regression coverage includes repeated replacement with unchanged free-space
accounting and eventual block reuse; mixed recursive delete/replace/create;
independent optical record-chain inspection; and an explicitly exhausted
allocator fixture that must preserve the original image. A fixed-size image
still needs enough unprotected free blocks for its entire staged allocation
plan. These remain bounded development Preview modes, not universal RRIP,
VAT, UDF Metadata or optical remastering support.
