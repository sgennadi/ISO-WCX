# ISO-WCX v0.21.6 — ISO filename compatibility and verified Update handoff

Stable candidate. Publication requires the full exact-source Stable matrix and real Total Commander acceptance on both architectures.

## Changes

- Correct decoding of primary ISO9660 extensionless identifiers such as README.;1, while retaining strict archive input validation and refusal of unsafe separators.
- Distinguish TC AddList/SubPath validation failures from on-disc identifier errors in local diagnostics without logging source filenames.
- Exercise four-view Dell-style offset-16 MBR 0xCD and appended EFI geometry, long Rock Ridge names, extensionless names and independent BIOS/UEFI optical boot.
- Update selects the verified ZIP outside the archive in an existing Total Commander instance. Checksum-only download and selection use a single explicit consent; installation still needs Enter and normal INF confirmation, followed by TC restart. Configured signing pins remain mandatory.
- Preserve the combined x86/x64 package and pinned optional wimlib 1.14.5. All existing release gates remain required.

## Limits

Original Dell T560 media and USB/HDD/Secure Boot are not certified. General hybrid F5 allocation, F7/Delete, read-only Type-1 ISO/UDF reauthoring and direct offline Update without Associate remain unfinished.

## Installation and publication

Obtain ISO-WCX-v0.21.6.zip from https://github.com/sgennadi/ISO-WCX/releases/latest only after publication. Verify SHA256SUMS.txt and signed-release authenticity when applicable. SHA-256 alone does not authenticate a publisher. Earlier releases are immutable. Unsigned publication of v0.21.6 requires separate explicit version-specific authorization and the protected release workflow.
