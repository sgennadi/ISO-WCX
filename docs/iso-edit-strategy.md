# ISO editing through Total Commander (design and current status)

**Goal:** F5 add/replace, Delete, and F7 create-directory from inside Total
Commander for supported optical images. No separate mount program, command
script, external WCX editor or runtime DLL. Never silently corrupt
BIOS/UEFI bootability, ISO9660/Joliet, UDF, Rock Ridge or hybrid
USB/CD metadata.

## Current safe capabilities

| Optical layout | Add/delete/resize | Same-length replacement |
| --- | --- | --- |
| Validated nonhybrid ISO9660 / Joliet, optional no-emulation El Torito | Native transactional rebuild, subject to boot-extent and name checks | Native transactional rebuild |
| Nonhybrid ISO9660 / Joliet + El Torito floppy/HDD emulation | **Preview:** add/delete/replace unrelated files only, with full boot-disk extent and MBR safety checks | Same limits; boot image files themselves immutable |
| Same layout with a bounded **all-zero** trailing pad | Preview native rebuild; PVD/Joliet sizes are synchronized | Preview native rebuild |
| Bounded but **unequal** Primary/Joliet volume sizes | Preview rebuild only after each namespace tree and path table is validated against its own descriptor; output sizes normalized | Same validation |
| Standalone UDF Type-1 2048-byte images | Preview F5, F7, Delete files and **empty directories**, gated by strict **unallocated bitmap or table**/FE/FID/LVID validation | Limited native writer Preview |
| ISO/UDF Bridge without boot catalog | Not supported | Preview: single contiguous existing UDF or shared ISO/UDF file, exactly same length; both namespaces validated |
| Bootable ISO/UDF Bridge | **Preview:** UDF-only F5 add, Delete files/**empty UDF directories**, F7 and bounded resize when strict Type-1 bitmap/FE/FID/LVID validation passes and ISO/El Torito remain immutable | Existing contiguous UDF-only or shared-extent equal-size payload replacement; embedded/complex replacements route to the protected UDF writer |
| Validated conventional **MBR-isohybrid ISO-only** (no UDF) | Blocked: a partition-aware ISO remasterer is required | **Preview:** existing non-boot ISO-visible file, same size only; byte-exact MBR/El Torito/metadata preservation |
| Validated conventional MBR-isohybrid ISO/UDF Bridge | Metadata edits, adds, deletes and resize blocked | Preview: same-size replacement of a contiguous existing UDF-only file, after protected-region validation |
| GPT-hybrid or unknown nonzero system area | Not supported | Not supported; preserve boot/partition metadata |
| **Rock Ridge + validated MBR-isohybrid ISO-only** | New files/F7/Delete blocked until RRIP/boot-aware metadata reauthoring | **Preview:** unique existing regular file, strictly equal size, same byte ranges, RRIP and boot preserved exactly |
| Other Rock Ridge, multi-extent and unrecognized variants | Not supported | Blocked if parser cannot guarantee all metadata is preserved |

These are *capability preconditions*, not blanket promises for any disc.
For individual archive failures, the WCX adapter records the native refusal
reason in `%LOCALAPPDATA%\ISO-WCX\Logs\edit-errors.log`.

## ISO-only MBR-isohybrid same-length F5 (Preview)

The ISO9660/Joliet writer now recognizes a conventional MBR-isohybrid
**without UDF** as a restricted payload-patching case. An ISO rebuild or
append is unsafe because it can change the extent map without updating
the image's MBR partitions. Only an existing ordinary ISO-visible file
may be replaced, with **exactly the same size**. F5 addition, Delete,
directory creation, resize, shared aliases and boot-image replacement
remain refused; unknown/GPT system areas are still unsupported.

The candidate target must have a unique, bounded file extent, no overlap
with any ISO directory/other file, path table, volume descriptor or
El Torito boot range. The entire original optical image is copied to a
private sibling transaction and only the intended payload extents are
patched. Both the staged ISO and its boot references are reparsed;
all bytes outside the changed file ranges (including the full 32-KiB
system area, MBR, vendor sectors, boot catalog and unused padding) are
compared against the original. Changed bytes are independently compared
with every F5 source stream before atomic commit. Cancellation and any
verification failure discard the private stage without modifying the
original. Windows' source-identity guard remains mandatory.

For a recognized Rock Ridge ISO, Total Commander's path is resolved through
the independent RRIP reader rather than assuming that an ISO9660 alias or
Joliet identifier has the same name. The resulting single physical extent
must match exactly one primary ISO record. A validated original image's
Rock Ridge NM/PX/CE metadata, MBR, unchanged Joliet descriptors (even when
a vendor originally declared mismatched volume sizes), boot catalog and
BIOS/EFI files remain byte-for-byte unchanged in the staged image.
This authorizes **equal-length replacement only**. It does not provide
safe new-file creation or deletion, nor certify USB/UEFI bootability.

Synthetic ISO-only MBR and BIOS/EFI El Torito scenarios are covered,
including a previously rewritten ISO with path tables, readback,
same-size enforcement, multi-file batch rollback and refusal to touch
an emulated boot floppy. Real USB/BIOS/UEFI startup of vendor media
still requires a separate field test and is **not certified**.


## Real-media ISO/UDF limitation: read-only UDF access type 1

A vendor WinPE ISO can contain a valid ISO9660 boot catalog alongside a
UDF Type-1 data namespace, but its UDF Partition Descriptor may advertise
`AccessType=1` (read-only) and contain **no Unallocated Space Bitmap nor
Unallocated Space Table**. A strict parser being compatible means the
existing UDF files can be listed; it does *not* authorize F5 to create files.
Do not invent free sectors, synthesize a tag-264 descriptor, or rebuild
only ISO9660: doing so would break UDF/ISO namespace consistency and may
change El Torito boot requirements. Exact-size content replacement through
the existing byte-preserving protected bridge route remains a distinct,
limited capability. F5 creation requires a separate coordinated ISO/UDF
image reauthoring engine and independent boot/namespace verification.

## Shared source-mutation guard for ISO/WIM (Preview)

Atomic staging now snapshots the original Windows file's volume serial,
file ID and NTFS `ChangeTime` in addition to its size and ordinary
`LastWriteTime`. These fields are rechecked immediately before replacing
the original. This detects common same-size external rewrites with restored
timestamps, and a different archive substituted under the same filename.
On unsupported/non-NTFS volumes the identity query may safely refuse an
edit; it does not silently disable this check.

The guard does **not** promise immunity from a malicious writer changing
the file during the last two system calls: this is not an exclusive file
lock, full multi-GB SHA-256 or TxF transaction. An unchanged-image test,
cancelled edit, in-place mutation, same-timestamp path swap and private
workspace cleanup are covered on Windows x86/x64, without mounting real
WIMs. Diagnostics use the fixed category `archive_source_changed` without
sharing private image names.

## ISO/Joliet full F5 data verification (v0.21.2 Preview)

A staged plain ISO edit is checked not only for valid ISO/Joliet directory
metadata, but also against **every requested F5 source file**. The writer
resolves each requested filename from the independently parsed staged tree,
verifies its type/length, and compares the full on-disc file extent in
bounded 64 KiB chunks against the source. Missing files, changed source
lengths, wrong bytes, duplicate/case-colliding targets and a
delete-and-recreate-under-removed-directory batch fail before atomic commit.
Deletion and directory creation are also checked against the staged tree.
These checks are additive to the byte-for-byte El Torito and system-area
guards. The ISO/UDF Type-1 writer keeps its existing independent staged
UDF payload readback and boot-extent verifier.

## El Torito floppy and hard-disk emulation (v0.21.2 Preview)

The plain ISO9660/Joliet writer no longer rejects **El Torito media types
1/2/3/4** merely because the boot catalog declares disk emulation.
This is not permission to edit the boot image itself:

- Floppy emulation uses the **exact** 1.2, 1.44 or 2.88 MiB media
  size. The full disk may be an ISO-visible file **or a hidden extent**,
  provided it is completely inside the declared volume and does not
  overlap any ISO file/directory, path table, descriptor, UDF metadata
  or another boot resource. All floppy bytes remain immutable.
- Hard-disk emulation still requires an ISO-visible, 512-byte-aligned
  full file with a valid MBR and bounded non-GPT partition entries.
  **Hidden HDD images remain read-only:** their length is unknown.
- El Torito's `SectorCount` is only the initial 512-byte BIOS load. It
  does **not** bound the full emulated disk. Conflicting, out-of-range
  or otherwise ambiguous images are rejected before editing.
- Original boot descriptor, raw boot catalog, system area and the **entire
  bounded emulated floppy/HDD extent** are immutable. The staged ISO is
  re-parsed and checked against the original protected byte ranges before
  the final atomic replacement.
- Unrelated ISO-visible F5 add/replace, Delete and directory edits may
  work after all ISO/Joliet and boot preflight validations pass. The
  referenced boot image file itself cannot be replaced or removed.
- Rock Ridge, ISO/UDF Bridge metadata remaster, GPT/isohybrid layouts,
  unknown system area and unverifiable boot metadata remain guarded.

Tests include independently generated emulation catalogs from xorriso,
the native ISO editor's transactional rollback and Win32/x64 WCX runs.
**This is still a Draft Preview**: preserving byte-identical boot data
cannot certify bootability of a modified real machine image.

## Field-reported ISO F5 restrictions (RC1 B1412)

The sanitized field report showed two independent WCX 24 refusals:
`emulated El Torito boot image is not an ISO-visible file` and
`ISO primary and Joliet volume sizes disagree`. Neither is a Total
Commander dispatch failure. A hidden **floppy** can now be safely
bounded by its media type and protected byte-for-byte during an unrelated
ISO rebuild; a hidden **HDD** remains refused. Independently valid
Primary/Joliet volume sizes may differ, but each descriptor's directory
tree and path tables must fit **inside its own declared volume**. The
transaction copies the complete physical image, rebuilds both namespaces,
normalizes their volume-size fields, verifies F5 payloads and original
boot bytes, and only then atomically commits.

Synthetic plain ISO and native Win32/x64 WCX tests cover both accepted
cases and rejection of truncated views, overlapping hidden boot files,
out-of-range path tables and unbounded HDD emulation. Real BIOS/UEFI
bootability of modified vendor ISOs still requires separate validation.

## Empty UDF directory Delete (v0.21.2 Preview)

Total Commander Delete can now remove a **UDF-only, already empty**
directory. The native Type-1 writer preserves the original parent FID
record length and marks it deleted, clears its obsolete ICB pointer,
checks the directory has no live file/subdirectory descendants, and
reclaims its uniquely owned FE and ShortAD blocks in the Space Bitmap.
The LVID free-block and (where recorded) directory counts are updated
atomically. Freed sectors are securely zeroed **only in the staged
image** and are not reused during the same transaction; independent
UDF/ISO readback and the immutable El Torito guard run before commit.

Nonempty directories, the UDF root, a directory with ambiguous ICB
ownership, an unavailable bitmap/LVID, and an ISO-visible boot directory
remain read-only. Recursive deletion is **not** enabled. Refused and
cancelled operations must leave the input byte-identical and create
no persistent workspace. Regression tests cover nested and external
parents, mixed F5+Delete, and bootable ISO/UDF Bridge.

## ISO/UDF Bridge protected allocator (v0.21.2 Preview)

The UDF Type-1 bitmap can legitimately list a sector as free **for UDF**
while an ISO9660 file, Boot Catalog, BIOS/EFI image, path table or directory
still occupies those same physical bytes. Previously a new UDF-only file
could pick such a sector, copy and edit the full image, then fail the final
optical guard because ISO metadata changed.

For Bridge F5/F7 and safe UDF-only changes, the ISO parser now feeds the
Type-1 allocator immutable physical ranges (system area, descriptors,
complete ISO-visible file/directory extents, El Torito catalog/boot spans,
and UDF anchor/VDS ranges). The allocator maps them to partition blocks,
sorts and merges the intervals and skips those blocks for *both* contiguous
FE/directory allocation and fragmented multi-ShortAD file allocation.

This is an **in-memory exclusion only**: no ISO/UDF namespace, original UDF
free-space bitmap or LVID count is rewritten to claim those blocks as used.
Only genuinely allocated UDF blocks are subtracted from free counts.
An existing UDF-only file whose FE or data extent overlaps an ISO-protected
range is rejected before writing, even if the UDF path has a different name.
The original byte-for-byte staged ISO/El Torito verifier remains mandatory.

The allocator now supports a reproducible synthetic bridge where the first
UDF-free sector belongs to ISO; it skips that sector and successfully adds
a UDF-only file elsewhere. A second fixture with *only* ISO-owned free
sectors must fail without a staged edit or source modification. This does
**not** enable ISO-visible metadata updates, real-world WinPE boot
certification, unsupported bitmap structures or GPT/isohybrid remastering.

## AOMEI Partition Assistant 10.12.2 WinPE field-report profile (2026-11-04)

The user's **read-only Export Image Structure** report describes a
781,320,192-byte (381,504-sector) ISO/UDF Bridge with a PVD declaring
381,213 sectors, El Torito boot catalog at LBA 349, UDF NSR02,
anchors at LBAs 256, 381,248 and 381,503, and **UDF** as the selected
filesystem. The ISO9660 primary namespace contains only
`boot.images/boot.catalog`, `BIOS-0.img` and `EFI-1.img`; the actual
WinPE files, including `sources/boot.wim`, reside exclusively in UDF.
A pure-ISO editor therefore cannot F5 these files.

The native payload-only bridge editor now recognizes existing files that
exist **only in UDF**. It requires exactly one contiguous nonsparse extent,
the same replacement length, an unchanged ISO9660 namespace, and strict
non-overlap with every ISO namespace extent, bounded El Torito boot-image
range, ISO/UDF descriptor and UDF peer-file extent. It stages an isolated
ISO copy, verifies both namespace parsers and exact replacement bytes,
then commits atomically. In a bootable ISO with zero or ambiguous El Torito
sector counts, editing remains disabled until the complete boot image
extents can be independently established.

**Preview support now implemented:** F5 new UDF-only files, F7 new
empty directories, Delete regular UDF files and file-size-changing
replacements are routed into the native Type-1 FE/FID/bitmap/LVID writer
when its strict parser and allocation checks succeed. The ISO9660 namespace
remains immutable, and every staged transaction must pass a byte-for-byte
El Torito/system-area/ISO namespace guard before commit. Deleting directories
and changing ISO-visible paths remain unsupported.

The actual AOMEI ISO has not been checked for a writable UDF bitmap, Type-1
partition map, or boot-extent compatibility. **Export Image Structure**
now includes `UDF NATIVE EDIT PREFLIGHT (READ ONLY)`, which reports
whether the parser accepts its metadata and whether a writable allocator
bitmap exists. A real-image boot test is mandatory before Stable.

## Universal Optical Edit Guard (Preview)

`include/iso_wcx/optical_edit_guard.hpp` is a reusable native validator
for immutable byte ranges. Each filesystem writer registers its protected
areas, then the guard compares the staged output byte-for-byte with the
original before the atomic commit, with cancellation and rollback.

For a bootable **ISO/UDF Bridge**, the UDF Type-1 writer is now connected
to this guard via a mandatory staged-image callback. New UDF-only files,
logical file deletion, directory creation and bounded replacement/resizing
are attempted by the existing native FE/FID/bitmap/LVID engine. Before
commit, the callback additionally reparses ISO9660, checks unchanged
descriptors and tree extents, and compares the full protected BIOS/UEFI
boot image/catalog, system area, ISO namespace data, UDF anchors and
volume descriptor sequences. The *original ISO remains untouched* if
any preflight or stage check fails.

El Torito's `SectorCount` describes initial loaded 512-byte sectors, **not
necessarily the full boot image size**. The guard always protects full
ISO9660 file extents containing a referenced boot LBA. A zero count
can be accepted only if that full extent is independently resolved
from the ISO file namespace; otherwise the write fails closed. Rock
Ridge/SUSP records may be carried through unchanged on a UDF-only edit,
but the module never regenerates RRIP or edits an ISO-visible file.

This is a constrained capability, not blanket rewrite support.
ISO-visible additions/deletions, modifications of ISO-shared names,
unsupported UDF allocation maps (VAT/Sparable/Metadata), a missing or
inconsistent writable bitmap, unbounded boot-image extents, and GPT/unknown hybrid layouts remain
**read-only**. A conventional validated MBR-isohybrid Bridge has the strictly
bounded existing UDF-only equal-length payload exception described above.

The synthetic dual-namespace test `universal_iso_udf_boot_preserving_edit`
and the format-agnostic guard test run on CI. A boot test on a
disposable copy of the real AOMEI WinPE image is still necessary before
a Stable release.

## Native editor decision flow (no mount tools)

1. Detect the optical layout from content: primary descriptor, Joliet, UDF
   VRS/AVDP, El Torito boot catalog, system-area/partition structures and
   trailing bytes. **Never** infer writability from an `.iso` extension.
2. Validate all directory entries, extent bounds, namespace aliases and
   boot ranges. Refuse ambiguous or overlapping extents; reject reparse
   and unsafe source paths.
3. Route to an existing safe native writer. A new file or changed length in
   ISO/UDF Bridge requires a **dual-namespace writer**, not an ISO-only hack.
4. Stage output beside the original (same volume). Apply all changes to
   the stage and preserve reserved sectors/boot information.
5. Reopen staged output; independently validate namespace trees, exact
   requested file bytes, volume descriptors, directory records, allocation
   structures and boot signatures before atomic commit.
6. Report progress/cancellation through WCX. Keep the original unchanged on
   unsupported inputs, cancellation and verification failure.

## El Torito floppy and hard-disk emulation (experimental Preview)

The plain ISO9660/Joliet native rebuild now recognizes boot catalog media types
1 (1.2 MiB floppy), 2 (1.44 MiB floppy), 3 (2.88 MiB floppy), and 4
(hard-disk emulation), in addition to no-emulation type 0. Previously F5 was
immediately refused on any emulated boot entry.

An emulated boot LBA **must** be the first sector of a regular ISO9660 file
extent; a hidden, ambiguous or partially mapped disk is not writable. Floppy
file size must precisely match the declared media type. Hard-disk images must
be 512-byte aligned, carry a valid MBR signature and have bounded, consistent
MBR primary partition entries; protective GPT and malformed partitions are
not accepted. The boot catalog's 512-byte SectorCount records initial loader
sectors only, **never** the full floppy/HDD disk length.

Only edits to unrelated ISO files and directories are permitted. Boot image
replacement, deletion, or edits to a containing directory are still refused.
The append-only writer compares the original system area, boot descriptors,
boot catalog, **entire emulated boot image file extents** and initial loader
ranges byte-for-byte before commit. This works with an ISO9660/Joliet image
only; ISO/UDF Bridge, Rock Ridge and hybrid system areas keep their existing
stricter constraints. Reparse and boundedness failures leave the original
image unchanged.

Synthetic regressions cover positive unrelated-file F5 for all four media
types and negative tests for unlisted boot images, wrong floppy size, missing
HDD MBR, out-of-bounds MBR partitions, and attempts to modify boot images.
These prove guarded byte preservation, not real BIOS/UEFI bootability. The
feature must remain Preview pending CI and disposable-machine boot testing.

## Independently mastered El Torito regression

The Linux Preview CI now uses a **test-only** xorriso binary to create a
disposable ISO9660/Joliet image with separate BIOS and EFI El Torito entries.
The default Rock Ridge/SUSP variant must refuse editing without modifying
the original; xorriso's documented `--norock` fixture produces the separately
supported ISO/Joliet variant. This does not enable Rock Ridge editing.
`independent_xorriso_dual_boot_iso_edit` verifies native F5 add/replace,
Delete, cancellation and rejection of boot-file edits. It compares the
raw El Torito catalog, BIOS and EFI payloads before/after each operation,
and independently reads edited files through xorriso. This cannot establish
BIOS or UEFI bootability of customer WinPE media; that still needs a real
disposable-machine test.

## Remaining work for full bootable ISO/UDF editing

- Author or integrate a **native synchronized ISO9660/Joliet/UDF metadata
  writer**: path tables, UDF FE/EFE/FID, logical volumes, partition bitmap,
  integrity/CRC and shared file data extents. Verify both namespace
  representations of each edited file.
- Preserve El Torito BIOS and EFI boot images/catalog; independently parse
  all referenced boot extents, not just starting sectors. Verify boot
  descriptors and retained payload hashes.
- Handle hybrid MBR/GPT/isohybrid alignment and backup GPT references, and
  intentionally reject layouts that cannot be rebuilt without changing
  their boot-chain semantics.
- Support Rock Ridge only after its SUSP/RRIP entries and relocated
  directories are safely regenerated; no symlink/device extraction.
- Validate on real WinPE and installer images **in disposable copies**.
  Tests must cover F5, replace, delete, nested directories, UTF-8,
  cancellation, long paths, low disk space and preserved bootability.

## Diagnose a specific ISO

In Total Commander open **Files → Pack → Configure… → Export Image Structure**,
choose the ISO, and review its read-only metadata report. The report now
includes declared-vs-physical ISO volume size, bounded trailer classification,
UDF anchor candidates including declared-volume boundaries and a cautious
editing-route hint. It never contains payloads, but does contain file paths;
review sensitive paths before sharing.

A mismatch between declared ISO9660 size and physical file length is **not**
proof of safe padding: only a fully inspected, bounded all-zero trailer can
enter the native ISO rebuild path. Nonzero trailer or UDF/hybrid boot
metadata always keep the stricter safeguards.

Do **not** publish this preview as Stable until Windows x86/x64 and
real-image verification are green.

## Dell-style additional descriptor set (field report, 2026-12-09)

The supplied read-only report describes a 2,992,308,224-byte RRIP/Joliet
bootable ISO, PVD 1,460,924 blocks, Joliet 1,450,684 blocks, additional
Joliet at LBA 33 (1,450,668 blocks), terminators at LBA 19 and 34, and a
164-block zero trailer. The 20 MiB EFI extent starts at block 1,450,684
and ends at the PVD boundary. A 16-block partition offset is plausible,
but neither the actual MBR/GPT geometry nor the additional PVD/root/path
tables was present in the old report. No original ISO was supplied.

The report now identifies later PVD/SVD candidates, their geometry and
MBR entry offsets; it also exports the first-set literal Joliet tree
instead of repeating the selected Rock Ridge tree. The existing guarded
hybrid RRIP writer is conditional, not universally disabled. Hybrid
images with an additional volume descriptor after the first terminator
now fail before staging, including equal-size F5. The original writer
only parsed the first set, which is insufficient for ownership proof or
synchronized remastering. A subsequent implementation must independently
validate the second namespace's addressing and synchronize all metadata
before enabling writes. The regression fixture tests refusal and byte-
identical rollback; it does not establish Dell media bootability.

### Guarded equal-length partition-offset F5

The next bounded profile recognizes an MBR ISO partition of type 0x17 or
0x83 starting at disk LBA 64 (optical LBA 16), with the second PVD at
physical LBA 32 and optional Joliet at 33. GPT, ISO/UDF, extra boot
descriptors and unsupported SUSP/relocation remain refused. Each view
has independent both-endian, dot/parent, path-table and SUSP continuation
validation. Corresponding absolute and relative file paths must map to
identical physical extents; the selected payload must have exactly one
owner in every view. All metadata and independent partitions stay
protected. Hidden boot images require an independently bounded EFI
partition. Existing staging and byte comparisons still apply.
Only equal-size F5 is authorized; add, resize, mkdir, delete and general
partition-offset remastering remain refused. The synthetic fixture
exercises successful payload-only replacement and rollback on malformed
mapping/path tables and independent partition overlap. No actual Dell
image or firmware boot test has been performed.

### Bounded partition-offset shrink

A nonempty existing regular file may also be shortened without relocation.
The independent traversal records each physical both-endian size field and
parent directory extent. Each field must belong exclusively to that parent
and must not overlap a path table, continuation, boot resource, other
partition or file payload. All two/four fields and the shorter payload are
staged together; the original file tail is left intact. Independent staged
reparse compares every record location, directory and payload mapping,
then overlay verification proves all non-planned bytes are unchanged.
Additional descriptors outside the recognized sequence are refused.
Growth, creation, directory operations and deletion remain unsupported.
The synthetic test covers byte-exact shrink and metadata partition overlap.

### Bounded partition-offset growth within the existing allocation

A nonempty regular file can grow only within its existing final optical
block. Growth never allocates another block or changes a volume size,
partition, directory extent, boot image, catalog or file start. The
additional bytes must be zero and the complete enlarged byte interval
must pass every existing ownership and protected-range check. All two or
four independently verified size fields change together. A staged reparse
compares the resized record mappings and exact overlay verification covers
all remaining bytes. Nonzero padding (including a previously retired
nonzero tail) is refused; allocation beyond the last owned block remains
unsupported. Tests cover exact growth to a block boundary, over-allocation,
nonzero padding, independent extraction and transaction cancellation.
This is a bounded profile, not a general-purpose Dell ISO remaster.

### Independently mastered partition-offset regression

The optional xorriso CTest builds real MBR offset-16 RRIP/Joliet images,
with and without dual El Torito entries, and locates the target record in
all four literal directory trees. It compares the entire edited image
against an exact byte plan and uses xorriso to extract from both the
absolute image and a separately sliced MBR partition. The dedicated
read-only CI workflow also runs on the ISO development branches without
cancelling the main PR's stable candidate matrix. These tests use inert
boot images and do not prove a Dell firmware ISO will boot.

### Joliet parent-record interoperability

The first independent xorriso fixture exposed a parent-record mismatch
not present in the synthetic fixture. In libisofs 1.5.x (see
https://sources.debian.org/src/libisofs/1.5.2-1/libisofs/joliet.c),
Joliet can write the current directory's geometry into its dot-dot
record. Accept the exact same-directory extent and size only for a
non-root Joliet parent record; never use it as a traversal edge or
change it. The true hierarchy must still agree with both path tables.
Primary ISO/RRIP and arbitrary other addresses remain strict. Independent
tests log the actual geometry and assert refusal without modification
for invalid parent pointers in all four views.

### Firmware boot regression (CI-only)

A separate real-boot regression masters a dual El Torito MBR offset-16
Rock Ridge/Joliet ISO with GRUB's real BIOS CD bootstrap and a FAT EFI
boot image. QEMU TCG executes SeaBIOS and non-Secure-Boot OVMF before any
edit, then after equal-length replacement, in-sector growth and shrink.
Serial output must contain the expected file read by GRUB, not merely a
boot menu. The full image is also compared against the byte-exact edit
plan; xorriso independently extracts both ISO views. Each EFI run uses
fresh firmware variables; every VM has a bounded runtime. All tools are
CI-only, not shipping dependencies. This covers optical firmware boot,
not USB/HDD boot, Secure Boot or Dell-specific firmware packages.


## Partition-offset regular-file relocation (development)

A validated non-GPT, non-UDF partition-offset ISO with a bounded common
zero tail can relocate an existing nonempty single-extent regular file
when the replacement no longer fits its old allocation. The writer
updates the both-endian LBA and length in all absolute and relative
Primary/Joliet records. Allocation begins after every known payload,
directory, path table, SUSP continuation, boot extent and protected
partition intersecting the shortest declared view. The candidate tail
is scanned in bounded buffers. A backwards scan locates its contiguous zero
suffix after the last nonzero sector, preserving all earlier bytes,
including retired data. No interior holes are inferred or reclaimed.
Old payload, original image length, partition map and boot data remain
byte-exact. The staged image is independently reparsed and checked against
all four physical mappings and the complete overlay before atomic commit.
No new files, directories, deletions, partition movement or arbitrary
vendor remastering are enabled by this change. Images without a sufficiently
large common zero tail continue to refuse relocation.

## Partition-offset new regular files (development)

An add-only F5 batch can create nonempty single-extent files in existing
RRIP/Joliet directories when all four absolute/relative views resolve the
same parent names, each existing directory has enough record capacity,
and a common verified zero tail can hold the payloads. Original directory
records are repacked without altering their literal bytes, path tables or
addresses. Directory padding must be zero. All original payload mappings,
visible Rock Ridge entries, boot structures, MBR/ESP and unmodified bytes
are checked before atomic commit. Mixed add/replace, missing directories,
empty files, ambiguous names, directory growth, deletion and arbitrary
partition remastering remain refused. Real vendor media with no common
zero tail still requires a separate remastering profile.

## Partition-offset regular-file deletion (development)

The four-view editor also unlinks existing, uniquely owned nonempty
single-extent regular files, retaining every old payload byte. It locates
all four literal records by physical ownership (including differing
Joliet aliases), rejects boot resources and overlapping/special/hard-linked
entries, then repacks only the existing parent directory extents. No
partition geometry, path table, directory LBA or allocation is changed.
Deletion of files with RRIP continuations, directory deletion, empty or
fragmented files and replacement mixed with namespace edits remain outside
this profile. Original deleted data is not securely erased or reclaimed.

## Partition-offset F7 empty directory creation (development)

A single new empty directory may be created at the root or under an
existing matching RRIP/Joliet directory. It allocates four separate
directory sectors from the verified common zero tail, inserts literal
parent records, updates inline Rock Ridge parent PX link counts and
rewrites both-endian path tables in their existing zero-padded capacity.
Parent indices are adjusted for the new ordered entry. Only authorized
path-table-size fields in the four descriptors change. All existing
payload mappings, directory locations, boot resources and partition
geometry remain verified. Multiple new directories in one batch, path
table or parent directory growth, missing parents, and PX link counts
stored in CE continuations remain refused. No actual Dell vendor media
is included in these tests.

## Partition-offset empty directory deletion (development)

A single empty directory can be unlinked from all four trees. Literal
records must contain only dot and parent entries, even when the visible
Rock Ridge listing hides special files. The writer retains the retired
sectors, removes the path-table entry, decrements subsequent parent
indices and updates the surviving inline parent PX counts. Existing path
tables must retain their rounded allocation size; RRIP continuation
retirement, nonempty directory deletion, alias ambiguity and protected
ranges remain fail-closed. The complete overlay and independent parser
must agree before commit. No retired data is reclaimed or securely erased.

## Partition-offset path-table relocation (development)

F7 can grow a literal L/M path table across its original rounded sector
capacity by allocating a new table in the verified common zero tail.
All mandatory and present optional table pointers are updated with the
correct byte order and LBA base. Old table sectors remain unchanged.
Rmdir can shrink a table across a sector boundary without reclaiming
retired sectors. Staged reparsing must reproduce the exact planned
auxiliary extent set and all surviving directory and payload mappings.
Existing directory allocation growth and partition expansion remain
outside this change. Independent xorriso regression forces a real Joliet
path table to cross the 2048-byte boundary and then shrink back.

## Partition-offset directory allocation growth (development)

Add-only F5 batches may relocate an existing full directory into a larger
allocation in the verified common zero tail. The plan updates all four
views' directory records, dot/parent references, mandatory and optional
path-table LBA fields, and a moved root's descriptor record. It preserves
original directory sectors, original file payloads, CE areas, table
allocation sizes, boot resources and partition geometry. The staged
parser must reproduce exactly the planned directory extent set and all
payload-to-parent mappings. Topology-changing operations that also need
directory allocation growth, images without sufficient common zero tail,
and arbitrary partition expansion remain unsupported. Synthetic root and
independent nested-directory growth regressions verify the new plan.

## Repeated partition-offset edits after retirement

The common allocator now finds the sector-aligned zero suffix after
all known extents and the final nonzero sector. Deleted files and
retired directory/table sectors no longer block subsequent edits if
a sufficiently large zero suffix remains. Nonzero sectors, partially
occupied sectors and all earlier interior holes remain untouched.
The shortest-view bound, protected regions and full transactional
readback remain unchanged. The contiguous-zero suffix scan now streams
in bounded buffers without a fixed byte quota. Regressions cover
repeated F5/Delete after F7/rmdir, an unreferenced nonzero marker at
the end of a sector, insufficient space, and cancellation. This is
not free-space reclamation or partition expansion.

## Terminal partition-offset ISO physical expansion (development)

The allocator may grow an image up to the real MBR address-space limit
when all four ISO descriptor views end exactly at EOF, the single
recognized MBR ISO container ends at EOF, no other partition exists,
and the MBR has no executable/unknown bootstrap. The original CHS
encoding must match a supported geometry or an LBA-only sentinel.
Only the MBR end CHS and length and the four volume-size fields change
in addition to the existing edit plan; all other original data is
preserved. Both namespace writers verify appended payloads and every
zero gap as well as the entire original prefix before committing.
Independent xorriso and synthetic tests cover physical growth, readback,
repeated growth and cancellation. GPT, UDF, executable MBR, unequal
volume ends, and Dell layouts with appended ESP remain excluded from
physical expansion. No USB boot compatibility is claimed by this profile.

## Appended ESP physical growth (development)

A capacity shortage in the four-view writer can now request a separate
private ISO expansion before an immediately adjacent, independently bounded
MBR type-0xEF ESP. The recognized Dell-style asymmetric descriptor ends,
MBR ISO length, EFI start and corresponding CHS fields, and exactly one
hidden no-emulation EFI El Torito load RBA are updated. The entire moved
suffix, including all ESP bytes and original padding, is independently
compared against its original location. A second four-view edit runs on the
verified private stage; only the outer transaction may replace the original.
Growth has no fixed 256 MiB quota or retry-count limit. Each retry advances
the ISO boundary within the 32-bit MBR LBA envelope, with a geometric
metadata reserve and cancellable streaming I/O. Real format/ownership,
single-file extent and memory-validation bounds remain enforced.
Independent regression covers both terminal and appended-ESP physical
growth beyond 256 MiB, plus cancellation after a private stage grows.
Unknown/executable MBR or nonzero system area
beyond the MBR, GPT/UDF, other partitions, unmatched CHS, visible payloads
in the suffix and unsupported boot aliases remain fail-closed. This profile
is optical-only and does not certify physical USB/HDD or Secure Boot.
Independent xorriso and SeaBIOS/OVMF regressions exercise the scaled Dell
geometry. Actual vendor media has not been tested.
