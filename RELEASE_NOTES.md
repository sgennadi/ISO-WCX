# ISO-WCX v0.21.9 — GRUB2 hybrid ISO growth and WIM progress fixes

## Changes

- F5 can expand a four-view partition-offset ISO before its adjacent EFI partition with one verified GRUB2 MBR template. The writer validates the catalog, absolute addresses, BIOS image ownership, block list and reserved area. It preserves boot code and checks the relocated EFI partition and trailer byte for byte before replacement.
- Export Image Structure reports the SHA-256 of the first 432 bytes of the MBR and more boot-layout details. Refusals distinguish an unknown bootstrap from unexpected reserved data.
- WIM progress shutdown services synchronous Windows messages while waiting for the worker thread. This addresses a possible hang during cleanup.
- The installer remains one combined x86/x64 ZIP with native Update and optional pinned wimlib. DiscUtils is a separate experiment.

## Compatibility

Generated GRUB2 media passed optical and disk boots with SeaBIOS and OVMF after each of two expansions. The tested MBR prefix SHA-256 is fd0ea3596eddaf552456c8ee823e108c4bc16d1effbab9654626c3ed3cf62476. This identifies the code template only. Actual Dell T560 media, other GRUB templates and Secure Boot remain unverified. Test on a copy, reopen it and verify extracted files before deployment. Unknown layouts remain protected. ESD/SWM remain read-only.

## Installation and publication

Open ISO-WCX-v0.21.9.zip directly in Total Commander or use Update on installations that accept unsigned releases. Verify the ZIP against SHA256SUMS.txt. This release is unsigned. Earlier releases remain unchanged.
