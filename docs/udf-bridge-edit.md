# ISO/UDF Bridge editing — development Preview

The native WCX edit core supports **specific validated ISO/UDF Bridge
profiles**, not arbitrary image rewriting. These are unreleased development
capabilities; the previously published Stable package is not retroactively
changed. No extra runtime DLL, helper executable or mount is required.

## Supported profiles and boundaries

| Profile | Bounded operation scope |
| --- | --- |
| Original shared-extent mode | Equal-length replacement where independently parsed ISO and UDF views refer to the same physical payload. |
| Sequential VAT | Restricted UDF 1.50/2.x append and mastering, including supported ISO-only/UDF-only/shared path transactions, mirrored subtrees, Level-3 sections, and selected MBR/GPT envelopes. |
| Read-only physical Type-1 mastering | Validated coordinated rebuild profiles, including shared multi-extent payloads; not unrestricted ISO/UDF reauthoring. |
| Writable physical Type-1 | Fixed-size shared creation, replacement, deletion, directory updates, fragmented allocation and selected MBR/GPT layouts with a validated free-space representation. |
| Sparable partition | Validated fixed-size standalone and bridge edits, identity and supported active spare mappings, bounded namespace operations and shared payload changes. |
| RRIP with optional Joliet, Sparable Bridge | Selected shared and independent regular-file operations, nested F5/F7 batches, directory growth/relocation, recursive mirrored deletion, Level-3 fragmented file creation/replacement/deletion and path-table reuse under unchanged topology. |

These rows are **not interchangeable**. Each implementation has its own
sector geometry, allocation map, record capacity, path mapping, boot/partition
constraints and namespace requirements. See the chronological implementation
profiles in [UDF Type-1 writer](udf-type1-writer.md) for exact restrictions.
Some edits need fresh disjoint staging allocations and may fail even when
the deleted file will free enough blocks for a subsequent transaction.

## Safety contract

- Parse both optical and UDF namespaces; prove the intended shared or
  independent mapping and reject ambiguous aliases and unsupported objects.
- Protect original boot, partition and unrelated optical metadata ranges.
  Never assume an unreferenced zero-filled extent is free.
- Stage in a sibling private image using verified copy/clone semantics.
  Independently reparse and verify the staged image, payloads, metadata
  and protected ranges before atomic replacement.
- On cancellation, allocator exhaustion, malformed metadata or an unsupported
  request, preserve the original image. No in-place destructive fallback.
- Do not equate a successful synthetic fixture with certification of every
  bootable Windows/WinPE or Linux installation ISO.

## Validation

CI exercises independent mkudffs/udfinfo/7-Zip and xorriso validation,
bitmap/table allocation, synthetic VAT/Sparable/RRIP/Level-3 layouts,
large-file streaming, MBR/GPT protection, repeated replacement/reclamation,
cancellation and rollback. Independent over-4-GiB jobs cover specific VAT,
physical Type-1, ISO/Joliet and shared payload scenarios. Real Total Commander
GUI F5/F7/Delete and actual BIOS/UEFI bootability of user media remain
necessary release validation.

## Historical original profile

The remainder of this document preserves the original same-length-only
implementation notes. Its restrictions describe **that early profile**,
not every later development writer.

ISO-WCX can update **file contents only** for a strict safe subset of
nonbootable ISO/UDF Bridge images. This feature lives inside the main
C++20 WCX DLL; no helper EXE, disk mount, driver or extra DLL is required.

## Preconditions

- The image is a valid cooked 2048-byte ISO9660 (optionally Joliet) **and**
  UDF bridge, and both parsers independently accept their metadata.
- The requested relative file path exists as a regular file in **both**
  namespaces. A file must have a nonzero size.
- The ISO LBA and UDF mapping point at the **identical physical byte extent**;
  UDF must use one nonsparse, nonembedded extent with no shared/overlapping
  mapping. More complex UDF allocation mappings are rejected.
- Replacement must have **exactly the same byte length**.
- El Torito bootable bridges are excluded from this initial write mode.
  Images with nonzero system-area hybrid boot code, Rock Ridge, complex
  ISO multi-extent layouts, or unsupported UDF structures are not rewritten.
- There is adequate free space beside the image for a full staged copy.
  No read/write locks may prevent replacement of the original image.

## Transaction and verification

The editor parses ISO and UDF, checks file maps, creates a sibling temporary
copy, patches only the validated file data range, reparses **both** staged
namespaces, and compares file bytes against the replacement source.
A failed check, cancellation, or unsupported mutation leaves the original
path intact. The staged file is atomically replaced only after validation.

## Not supported

No directory creation/removal, adding/deleting files, resizing, UDF FE/FID
metadata writes, free-space allocation, updating VAT/metadata partitions,
repairing corrupted UDF, NTFS metadata restoration, or rewriting El Torito
on bridged media. UDF-only Type-1 images have a separate limited native writer, including
bitmap-backed new files and empty directories in compatible embedded parents.

UDF-only Type-1 files have a separate, strictly limited native writer for
in-allocation size updates and FID deletion; these new features **do not**
extend to ISO/UDF Bridge volumes. See [UDF Type-1 writer](udf-type1-writer.md).

The test suite builds a self-contained synthetic ISO/UDF Bridge with a shared
file data extent, tests successful replacement through the same WCX edit
core, independently reads back ISO and UDF, and tests rollback when the
file sizes or extents differ or the image is bootable.

This remains **Preview**: a broad real-media interoperability corpus and
manual Total Commander GUI testing are still required.
