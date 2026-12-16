# Changelog

## v0.21.10 — candidate — Dell T560 appended EFI partition growth

- Infer additional consistent MBR CHS geometries from all four original CHS/LBA pairs; preserve previously supported profiles and refuse ambiguous updated encodings.
- Reproduce the reported Dell 178-head, 32-sector geometry, cylinder saturation and repeated growth with exact field regression tests.
- Verify optical and disk BIOS/UEFI boots after moving the ESP twice in a generated GRUB2 image. Actual Dell ISO and Secure Boot remain unverified.
- Improve read-only GRUB2 system-area diagnostics.

## v0.21.9 — released — GRUB2 hybrid ISO growth and WIM progress shutdown

- Allow physical expansion before an adjacent EFI partition for one verified GRUB2 MBR profile. Check the boot pointers, catalog ownership, diskboot block list and reserved bytes before relocation.
- Report the first 432 MBR bytes as a SHA-256 digest and distinguish unsupported boot code from nonzero reserved data. Inspect hybrid boot layout without changing the image.
- Service synchronous Windows messages while joining the WIM progress thread to avoid a shutdown stall. Keep the existing timeout tests.
- Test two consecutive expansions with optical and disk BIOS/UEFI boots on generated media. Actual Dell media and Secure Boot remain unverified.

## v0.21.8 — released — Physical ISO expansion before an appended EFI partition

- Expand the validated four-view partition-offset MBR ISO before an adjacent hidden EFI partition, preserving the complete relocated ESP and trailer.
- Update exact asymmetric volume sizes, recognized MBR geometry and the bounded El Torito EFI reference in a private transaction.
- Remove artificial 256 MiB allocation/growth and fixed retry-count limits for supported partition-offset layouts; retain format and ownership checks, bounded memory and cancellation.
- Independently verify large F5, repeated growth, source rollback and optical BIOS/UEFI boot of reconstructed Dell-style geometry.
- Retain the single native x86/x64 installable ZIP and verified automatic Update. Original Dell vendor media and USB/HDD/Secure Boot are not certified.

## v0.21.7 — released — Partition-offset ISO editing and bounded expansion

- Add, replace, relocate and unlink regular files across all four validated absolute/relative ISO9660/Rock Ridge and Joliet trees.
- Create and remove individual empty directories, update path tables and relocate full path tables or directories into verified zero suffixes.
- Preserve retired sectors and allow subsequent edits after the last occupied sector.
- Expand a strictly validated single terminal MBR ISO partition by up to 256 MiB per transaction; appended ESP, GPT/UDF, executable MBR and unequal volume ends remain excluded.
- Exercise native Total Commander SubPath and DeleteList transport, precise path refusal diagnostics, independent xorriso readback, cancellation and complete overlay verification.
- Retain combined x86/x64 ZIP, pinned wimlib and verified native Update with no new association dialog in supported installations. No real Dell T560 vendor-media certification.

## v0.21.6 — released — ISO filename compatibility and automatic offline Update

- Decode standard extensionless primary ISO9660 identifiers without relaxing host path validation; distinguish TC argument errors from on-disc name errors.
- Cover scaled Dell offset-16 geometry, independent Rock Ridge/Joliet files without extensions and real BIOS/UEFI optical boot.
- Install a verified newer Stable release directly from Settings, gracefully close and restart the original Total Commander, replace only unchanged members of the previous verified package, preserve associations and retain transaction recovery data. No shipped setup executable or Associate dialog for supported direct upgrades.
- Keep verified ZIP selection/INF as an explicit fallback, including the first upgrade from v0.21.5 or older.
- Require native GUI direct-update acceptance and independent new-process crash recovery tests on x86/x64 as well as genuine INF acceptance. A recovery core is tested; automatic recovery after all installer processes or the machine terminate remains unfinished.

## v0.21.5 — released — Hybrid ISO and selected-image export

- Preselect the active Total Commander caret image for Export Image Structure; retain manual browsing, Unicode and read-only behavior.
- Recognize MBR 0xCD as a strictly validated offset-16 ISO candidate, including independent appended-EFI and optical BIOS/UEFI fixtures.
- Require real TC x86/x64 export acceptance on the exact Stable ZIP; retain all existing release gates.
- Prompt-free upgrades remain separate work; the existing INF installation path is unchanged.

## v0.21.4 — released — Hybrid ISO and Update

- Bounded existing-file replacement in validated partition-offset Hybrid ISO layouts.
- Explicit unprovisioned updater downloads with SHA-256 integrity checking and consent. Configured signing keys remain mandatory.
- Retain exact-package QA, pinned optional wimlib and combined x86/x64 installation.

## v0.21.3 — released — Fast ISO/UDF and WIM

- Default Windows asynchronous exact protected-byte verification, serial fallback, and single-pass ISO staging.
- Guarded metadata caches and bounded extent ownership lookup.
- Optional pinned wimlib direct updates for eligible ordinary files across WIM indexes; native fallback and transactional readback.
- One combined installer with upstream DLLs, corresponding source and notices. ESD/SWM remain read-only.
- Retain signed publication gate and full native regression matrix.

## v0.21.2 — candidate — transactional ISO/UDF, WIM cleanup and authenticated updates

- Expand guarded native ISO/UDF transactions for validated physical Type-1,
  sequential VAT, Sparable, fixed MBR/GPT Bridge and RRIP/Joliet profiles.
- Support bounded Level-3 fragmented shared files, F5/F7 additions, mixed
  replacement and recursive deletion; protect boot/partition metadata and
  verify ownership before reclaiming blocks.
- Improve WIM cleanup diagnostics, lock detection, cancellation and large
  image progress; retain WIMGAPI Apply/Capture for supported unsplit WIM.
- Require a provisioned ECDSA P-256 key and exact signed SHA256SUMS.txt
  before offering downloaded Stable ZIP installation. Without a key, use
  the official manual-download page. RC installation remains manual.
- Separate the tested candidate build from protected, offline-signed
  publication. Preserve earlier release tags and assets unchanged.
- Verify both WCX architectures, exact ZIP contents, INF and license;
  derive next-patch Preview version from the CMake project.
- Extended independent optical/UDF, C++20/C++26, sanitizer and CodeQL
  regression coverage. Actual host/boot acceptance and production signing
  remain distinct release gates, not implied by a source version bump.

## v0.21.1 — 2026-11-13 — guarded ISO/WIM F5, native repair and modern updater

- Guard ISO9660/Joliet F5/Delete writes with preserved boot metadata
  and independent El Torito test fixtures; unsupported layouts refuse writes.
- Improve multi-index WIM Apply/Capture diagnostics and ACL-aware
  temporary workspace cleanup without changing the original on failure.
- Integrate Total Commander WCX association audit and offline repair
  with backup, explicit consent and protected third-party mappings.
- Modernize Windows warning/update dialogs; add separate installation consent,
  Stable/Preview channel selection and high-DPI Configure scrolling.
- Add privacy-preserving in-process F5 dispatch diagnostics and verify
  packaging of both Win32 and x64 WCX in one ZIP.
- Real edited WinPE bootability requires further hardware/VM validation;
  v0.21.0 assets/tags remain immutable.

## v0.21.0 — 2026-10-25 — in-process image structure export and read-only WIM metadata checks

- Add the built-in **Export Image Structure** button under Total Commander
  WCX Configure... for UTF-8, read-only image tree and ISO/UDF boot metadata
  reports without `disc_inspect.exe` or an external helper (PR #62).
- Read-only WIM resource-table preflight plus bounded uncompressed
  metadata directory/security/stream tree decoding with malformed-fixture
  tests (PR #63, #64). This is **not** a fast WIM writer.
- Keep Windows WIMGAPI Apply/Capture for WIM editing; improvements to
  WIM progress/cancellation and verification from v0.20.0 remain.
- Explicitly exclude bootable hybrid ISO/Joliet deletion (PR #65) pending
  real-image validation; do not enable dangerous writes in Stable.
- Package VS2026 Win32/x64 C++26 draft binaries only after complete CI,
  SHA256 package verification and a release-metadata version-consistency gate.
- Preserve v0.20.0 release tag and original assets without modification.

## v0.20.0 — 2026-10-25 — VS2026 C++26, fixed VHDX FAT and WIMGAPI safety

- Native WCX Win32/x64 compiled with Visual Studio 2026, MSVC 19.50+
  and experimental C++26 draft flags, with compiled dialect enforcement.
- Add bounded FAT12/16/32 `partitionN/` writes in fully mapped fixed VHDX:
  private physical clone, CRC32C paired headers and full bytewise readback.
- Improve WIM edit progress in Total Commander, verify changed streams only
  after rebuilding, and test cancelling an empty-folder update without
  changing the original WIM (PR #61); full Apply/Capture remains required.
- Guard WIM/ESD enumeration from Win32 WIMGAPI's observed extra 16-byte
  output; preserve native system-WIMGAPI backend and unchanged WCX ABI.
- Gate Stable publication on VS2026 C++26 and C++20 compatibility Win32/x64,
  Linux GCC14/Clang19 C++26, QEMU FAT VHDX/VHD, >4-GiB UDF, sanitizers,
  WIM, CHD, MDS/MDX and integrity checks.
- Preserve immutable existing v0.19.0 release and updater opt-out.

## v0.19.0 — 2026-10-25 — Built-in updater, FAT16/32 and dynamic VHD Preview

- Built-in optional automatic Stable update checks and manual Check now,
  secure HTTPS ZIP/SHA256 verification, never replacing a loaded WCX DLL.
- Native transactional FAT12/16/32 Unicode VFAT editing with cloned,
  disk-backed staging in standalone floppy and MBR/GPT RAW/IMG partitions.
- Validated FAT partition edits in fixed VHD without modifying unrelated
  partitions, sector map or end footer.
- Strict checksummed native dynamic sparse VHD reader with physical BAT,
  per-sector bitmap and zero-filled unallocated regions.
- **Preview:** FAT partition editing in clean dynamic base VHD v1 through
  full logical-RAW staging, changed-sector BAT/bitmap allocation, complete
  independently verified logical readback and atomic replacement.
- Stricter clean VHDX metadata/region/payload validation; VHDX remains
  read-only, as do differencing virtual disks and non-FAT volume writes.
- CI: Windows x86/x64, Linux/Clang sanitizers, QEMU/Microsoft interop,
  FAT rollback and independent large UDF validations required for Stable.

## v0.18.0 — 2026-10-25 — Stable Core + Floppy VFAT/IMZ Preview

- Raw IMA/IMG/VFD/FLP floppy reading with native FAT12/16/32 superfloppy
  detection; BIF FAT boot-image browsing and byte-exact opaque boot extraction.
- Native transactional FAT12 writing with long Unicode VFAT filenames
  (Cyrillic, Hebrew and emoji), checked 8.3 aliases and nested folder changes.
- Native WinImage IMZ ZIP Stored/Deflate read-only decoding using static
  zlib, strict ZIP metadata verification, CRC32 and decompression limits.
- Add IMA/VFD/FLP/BIF/IMZ installer associations without extra runtime DLLs.
- New regression tests for VFAT long names, 8.3 collisions, malformed ZIP,
  damaged FAT tables and fail-closed rollback. Full Windows x86/x64, Linux,
  sanitizer and independent large-UDF release checks remain mandatory.
- FAT12 writer, IMZ reader, UDF Type-1 mutations and advanced optical formats
  retain explicitly documented Preview limitations inside Stable packaging.

## v0.17.0 — 2026-10-25 — Stable Core + Transactional UDF Preview

- UDF physical Type-1 writer: atomic multi-file/mkdir batches and mixed
  create/replace/delete operations, including nested paths and rollback.
- UDF bitmap and LVID: bounded multi-ShortAD allocation and >4-GiB files,
  safe deleted FE/data sector reclamation, next-transaction block reuse,
  reclaimed FID slot reuse and independent mkudffs/7-Zip verification.
- UDF staging performance: optional Linux reflink / Windows block cloning
  with automatic sparse streaming fallback and SHA-256 parity tests.
- CHD v5 CDDA WAV/RF64 support with synchronized decoder access and
  full >4-GiB RF64 SHA-256 validation.
- Additional Preview interop for native MDS v2/MDX image data-track decoding.
- Stable release gates: Windows x86/x64, Linux C++20, ASan/UBSan, real and
  >4-GiB UDF readback, SHA256-checked installer ZIP. UDF write remains
  experimental for compatible UDF-only Type-1 media; no universal writer.

## v0.16.0 — 2026-10-24 — Stable Core

- First Stable packaging channel with installable Total Commander ZIP for
  Windows x86 and x64 and checksum verification.
- Native exFAT plus bounded experimental ext2/3/4 and NTFS volume readers.
- Long ISO9660/Joliet filenames, Unicode surrogate pairs, safer El Torito edits.
- Restricted same-size ISO/UDF Bridge content replacement.
- Restricted existing-file UDF Type-1 replacement, in-allocation resize and
  logical FID deletion; UDF-only .iso/.udf content-based dispatch.
- Better installer registration and English/Russian installation guidance.

No unsupported UDF block allocation or general ISO/UDF rebuilding is
advertised as stable. See RELEASE_NOTES.md and PREVIEW.md for limitations.
