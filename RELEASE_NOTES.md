# ISO-WCX v0.21.2 — Transactional ISO/UDF and authenticated updates

Native Total Commander WCX for Win32/x64, using Visual Studio 2026 with
the experimental MSVC C++26 draft mode. Both plugin architectures share
one installable ZIP; no required setup EXE, CMD, parser DLL or mount
service. Advanced writing profiles remain deliberately restricted.

## Changes since v0.21.1

- Guarded ISO/UDF transactions for validated physical Type-1, sequential
  VAT, Sparable, fixed MBR/GPT Bridge, and RRIP/Joliet profiles.
- Coordinated F5/F7, replacement, recursive deletion, Level-3 shared
  multi-extent payloads and bounded directory/path-table changes. Preserve
  protected boot/partition ranges and independently verify staged results.
- WIM early lock detection, bounded cleanup diagnostics, progress and
  rollback improvements. WIMGAPI Apply/Capture remains the supported
  unsplit WIM editing backend.
- Authenticated Stable updater: pinned ECDSA P-256 public key, exact
  SHA256SUMS.txt signature and ZIP digest verification; manual-only mode
  without a provisioned key. No unsigned automatic-download fallback.
- Separate protected offline-signed publication, exact archive provenance,
  unified x86/x64 package validation, license inclusion, and automatic
  next-patch RC identity.
- C++20/C++26 Windows/Linux regression matrix; independent mkudffs,
  udfinfo, 7-Zip, xorriso, QEMU and over-4-GiB fixtures; sanitizers,
  parser fuzzing and CodeQL.

## Limitations and validation

Stable distribution does not mean universal ISO/UDF or filesystem writing.
Each experimental write profile has strict layout and ownership checks.
Unsupported variants must fail without altering the original. ESD/SWM
and arbitrary NTFS/ext4 writes remain unsupported. A multi-gigabyte WIM
may still require substantial time and NTFS scratch space. Successful CI
does not certify every real BIOS/UEFI/Secure Boot image or Total Commander
host configuration. See PREVIEW.md and docs/host-validation.md in the
repository; test real media on disposable copies.

This version's candidate can be published only after exact-head CI,
production signing, provenance review and real-host acceptance. Source
version metadata and a successful CI ZIP do not themselves publish a release.

## Installation

Once the release is published, download ISO-WCX-v0.21.2.zip from
https://github.com/sgennadi/ISO-WCX/releases/latest along with
SHA256SUMS.txt and SHA256SUMS.txt.sig. Verify the signature against the
independently trusted public key and the archive digest. Open the ZIP
in Total Commander, confirm pluginst.inf installation and restart.
The plugin never overwrites a loaded WCX during its update check.

Older releases and tags remain unchanged.
