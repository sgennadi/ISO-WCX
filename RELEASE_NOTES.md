# ISO-WCX v0.21.5 — Hybrid ISO and selected-image export

Stable candidate. Publication requires the full exact-source Stable matrix and real Total Commander acceptance on both architectures.

## Changes

- Export Image Structure starts with the image under the cursor in the active Total Commander pane. Unicode names and manual selection of a different image are supported.
- Recognize MBR type 0xCD as a candidate for bounded existing-file changes in validated partition-offset Rock Ridge/Joliet layouts with an appended EFI partition. Keep all four namespace/extent ownership checks and protected boot ranges.
- Independent xorriso fixtures and SeaBIOS/OVMF optical boot regression tests cover the new profile. Original Dell T560 media, general hybrid allocation/F7/Delete, USB/HDD boot and Secure Boot are not certified.
- Preserve combined Win32/x64 installer ZIP, pinned optional wimlib 1.14.5 and native WIMGAPI fallback; ESD/SWM stay read-only.
- Retain HTTPS/SHA-256 download and explicit installation consent. Pinned signing keys require signature verification. Prompt-free upgrades without Associate dialogs are separate unfinished work (#128); this release still uses Total Commander's INF installer.

## Installation and publication

Obtain ISO-WCX-v0.21.5.zip from https://github.com/sgennadi/ISO-WCX/releases/latest only after publication. Verify SHA256SUMS.txt and, for signed releases, the signature against an independently trusted public key. SHA-256 alone is not publisher authentication. Open the verified combined ZIP in TC and restart TC. Unsigned publication has been authorized for v0.21.5 only. The automatic handoff still requires an empty release public-key configuration, successful exact-current-main candidate acceptance, verified artifacts and the protected stable-release environment. The manual publisher retains explicit version-specific consent. This authorization does not extend to future releases. Earlier releases are immutable.
