# ISO-WCX v0.21.10 — Dell-style appended EFI partition CHS geometry

## Changes

- Fix the reported `appended ESP expansion requires recognized MBR CHS geometry` refusal. Infer consistent nonstandard CHS geometry from all four original CHS/LBA endpoints and refuse ambiguous relocation encodings.
- Preserve the prior working GRUB2, ISO, WIM and Update paths. Keep the MBR bootstrap, BIOS boot image, EFI partition and trailing bytes protected; update only verified geometry and boot references.
- Improve the read-only system-area report when the GRUB2 template is recognized.

## Verification and compatibility

Exact reported Dell T560 CHS endpoints use 178 heads and 32 sectors, including cylinder-1023 saturation. Regression tests cover relocation across that boundary, repeated growth and corrupt geometry. Independent generated GRUB2 media cover both optical and disk boots in SeaBIOS and OVMF after two expansions. Actual Dell T560 media and Secure Boot remain unverified. Use a copy of production firmware media and separately validate its boot and payload integrity.

## Installation

Open ISO-WCX-v0.21.10.zip in Total Commander or use Update on installations that accept unsigned releases. A single ZIP contains x86 and x64. Verify SHA256SUMS.txt. Earlier releases remain unchanged.
