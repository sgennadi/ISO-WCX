# ISO-WCX v0.21.3 — Fast ISO/UDF and WIM

Stable-channel candidate; publication requires the full release matrix,
real Total Commander installer/host acceptance and license review. Signed
publication requires an independent offline signature. A separate,
maintainer-authorized unsigned v0.21.3-only route retains the same
protected publication and exact acceptance gates. This source is not a
published release.

## Changes since v0.21.2 candidate (also includes its v0.21.1 improvements)

- ISO/UDF: guarded single-pass staging for eligible existing extents,
  bounded ownership lookup, asynchronous exact protected-range readback
  on Windows by default, and serial fallback. No weakening of verification.
- ISO and WIM panel metadata caches with source identity and sharing checks.
- WIM: optional dynamically loaded wimlib 1.14.5 for eligible ordinary-file
  add/replace/delete, including batches across indexes in one transaction.
  Original archive remains unchanged until independent WIMGAPI readback
  succeeds. Missing/incompatible DLL or unsupported edit uses the native
  engine where supported; failure after staging rolls back.
- Preserve cancellation, progress, boot index, WIM identity, integrity
  configuration and unrelated indexes. No DISM executable at runtime.
- One x86+x64 ZIP; pinned library DLLs, upstream source archive, notices
  and local rebuild instructions included. No setup EXE, CMD or PS1.
- Retain protected signed-updater verification and immutable release tags.
- Fix fallback WIM progress shutdown on both architectures.

B48 RC was tested through actual WCX exports, real Total Commander
11.58.1 x86/x64, 5+ GiB WIM operations, independent DISM, and exact
package validation. These results are not a substitute for tests on
the newly compiled Stable-channel candidate.

## Limitations

ESD and SWM remain read-only. Directory/index operations and unsupported
direct edits use the existing native engine where supported. The tested
ISO/UDF write profiles remain bounded; this is not a universal remasterer.
Keep sufficient NTFS free space and use disposable copies. BIOS/UEFI boot
compatibility is not universally certified. Optional local wimlib rebuilds
must retain compatibility and an explicit compile-time SHA256 pin; see
WIMLIB-REBUILD.md. License notices and source accompany the library.

## Installation

Once published, download ISO-WCX-v0.21.3.zip and SHA256SUMS.txt from
https://github.com/sgennadi/ISO-WCX/releases/latest . For signed assets,
verify SHA256SUMS.txt.sig with an independently trusted key, then the ZIP
digest. An explicitly unsigned release provides checksum integrity only,
not publisher authentication. Pinned-key updaters refuse unsigned releases. Open the ZIP in Total Commander, confirm the
plugin installation and restart all Total Commander instances. Older
release tags and assets remain unchanged.
