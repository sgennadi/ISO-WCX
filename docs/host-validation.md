# ISO-WCX real-host release acceptance

CI validates the parsers, synthetic images, native WCX ABI and packages.
It does not certify every real Total Commander operation or bootable ISO.
This checklist records results on the **exact candidate build**, not a
previous RC or another source commit. Never use the only copy of an image.

## Preconditions

- Windows x64 with both Total Commander Win32 and x64, plus the intended
  Windows version(s) and normal/domain administrator contexts.
- Install the combined RC ZIP via pluginst.inf. Restart TC and record
  the WCX build, bitness, exact source SHA, CI run and package SHA-256.
- Use a dedicated local NTFS test directory, enough space for staging,
  nonproduction image copies and an isolated VM for boot tests.
- Keep pristine fixture copies outside the edit directory. Record original
  SHA-256 (PowerShell Get-FileHash -Algorithm SHA256).
- Do not bypass unsupported-layout refusals, delete unknown scratch folders,
  change production permissions or disable Secure Boot just to pass a test.

## Matrix

| ID | Fixture and action | Acceptance |
| --- | --- | --- |
| H01 | TC Win32 and x64 installation, restart, Ctrl+PgDn | Correct bitness, version, associations; unrelated WCX mappings preserved. |
| H02 | ISO9660/Joliet disposable ISO: F5 add, replace; F7 nested folder; Delete | Reopen in TC and independently inspect/extract; compare intended file hashes and unchanged files. |
| H03 | Windows/WinPE ISO/UDF Bridge: copy real AOMEI and T560-class media where available; export structure before and after | All intended changes visible in independently readable views; unsupported layouts rejected without changing original bytes. |
| H04 | Actual supported bootable ISO copied from H03 | Verify El Torito/partition layout; boot original and edited copies in BIOS/UEFI VM as applicable; test Secure Boot where original supports it. |
| H05 | Validated RRIP/Joliet/Sparable fixture: nested F7, mixed F5/recursive Delete, repeated replacement, fragmented Level-3 payload | Correct visible namespace and independent data SHA-256; no unexpected protected range changes; no crash or malformed tree. |
| H06 | UDF or ISO Level-3 payload over 4 GiB on supported fixture | Compare exact byte size and independently extracted SHA-256; check both namespaces where bridged. |
| H07 | boot.wim, ordinary unsplit WIM: open image2, add/replace/delete nested test data | Existing indexes and unrelated files intact; reopen in TC and use independent Windows WIM readback on a disposable copy. |
| H08 | Multi-gigabyte install.wim with multiple indexes | Responsive visible open/edit progress; file operation and cancel; verify selected index and unrelated indexes; no promise of instant Apply/Capture. |
| H09 | Elevated TC as a domain administrator, local NTFS workspace with protected test ACL; repeat H07 and cancel | Scratch cleanup succeeds or reports the exact bounded failure; no abandoned WCX-owned workspace; never delete unrelated paths. |
| H10 | Deliberately hold a source WIM handle without delete sharing | Early safe refusal; original hash unchanged; no long Apply/Capture before lock detection. |
| H11 | Cancel staged ISO/UDF/WIM changes and try a validated insufficient-space or unsupported-layout fixture | Compare original SHA-256 byte-for-byte; verify no unintended changes; no destructive fallback. |
| H12 | Configure at 100% and 200% scaling, EN/RU | Every control reachable, scroll/focus does not trigger actions; update channel and version labels readable. |
| H13 | Updater without pinned production key; with independently signed test-only release in a controlled test environment | Manual-only mode never downloads installer; signed mode rejects wrong key, altered manifest or ZIP; Later/Cancel never opens installer; RC remains manual. |

H03 and H04 must use media the operator is authorized to modify. A failure
of a supported write is a defect; a safe refusal of an unsupported layout
is expected but is **not** evidence that the requested editing is supported.
For H13, do not distribute a WCX containing an ephemeral test public key.

## Evidence and sign-off

Record for each case: build/bitness, fixture type, operation, PASS/FAIL/
UNSUPPORTED/NOT RUN, independent readback result and original/staged
hash when relevant. For cancellation/refusal, an identical source hash is
mandatory. Report unexpected F5 results using Configure > Export diagnostics
from the same loaded TC process; PackFilesW dispatch distinguishes a host
association problem from a writer error. Export Image Structure is useful
for unsupported optical profiles, but includes paths/names: inspect before
sharing. Do not upload user images, license keys, personal paths or credentials.

A new Stable needs successful exact-head CI, independently provisioned
release-signing key, reviewed publication configuration, resolved source
provenance and documented real-host acceptance. Missing or NOT RUN evidence
must remain explicitly unverified. This checklist is not a test result.
