# ISO-WCX v0.21.6 — ISO filename compatibility and verified Update handoff

Stable candidate. Publication requires the full exact-source Stable matrix and real Total Commander acceptance on both architectures.

## Changes

- Correct decoding of primary ISO9660 extensionless identifiers such as README.;1, while retaining strict archive input validation and refusal of unsafe separators.
- Distinguish TC AddList/SubPath validation failures from on-disc identifier errors in local diagnostics without logging source filenames.
- Exercise four-view Dell-style offset-16 MBR 0xCD and appended EFI geometry, long Rock Ridge names, extensionless names and independent BIOS/UEFI optical boot.
- Candidate Stable Update connects the native offline worker to Settings: verify both release archives, stage the exact installed WCX, request graceful TC exit, transactionally replace existing members, preserve associations and restart the original executable with the active INI. The verified ZIP/INF fallback is explicit when the installed layout or permissions cannot be safely validated. Configured signing pins remain mandatory.
- Preserve the combined x86/x64 package and pinned optional wimlib 1.14.5. All existing release gates remain required.

## Limits

Original Dell T560 media and USB/HDD/Secure Boot are not certified. General hybrid F5 allocation, F7/Delete, read-only Type-1 ISO/UDF reauthoring remain unfinished. The new live WCX worker/UI route requires production acceptance; persistent recovery data is retained, while automatic post-crash recovery UX and cleanup are unfinished.

## Installation and publication

Obtain ISO-WCX-v0.21.6.zip from https://github.com/sgennadi/ISO-WCX/releases/latest only after publication. Verify SHA256SUMS.txt and signed-release authenticity when applicable. SHA-256 alone does not authenticate a publisher. Earlier releases are immutable. Unsigned publication of v0.21.6 requires separate explicit version-specific authorization and the protected release workflow.
