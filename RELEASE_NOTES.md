# ISO-WCX v0.21.8 — Partition-offset ISO growth with appended ESP

Stable candidate. Publication requires all exact-source Stable gates, including genuine Total Commander acceptance, to succeed.

## Changes

- Extend the native four-view partition-offset ISO writer to grow before an immediately adjacent, independently bounded hidden MBR EFI partition.
- Preserve the complete relocated EFI image and trailing padding; update only the validated MBR CHS/LBA fields, asymmetric Primary/Joliet volume ends and one hidden no-emulation EFI El Torito load address.
- Remove the artificial 256 MiB growth/zero-tail scan and fixed retry-count limits for supported partition-offset layouts. Enforce actual MBR addressability, ISO extent limits, bounded-memory validation and cancellation.
- Reparse all four namespace mappings and verify every unchanged source byte, including the relocated suffix, before the ordinary F5 transaction and final atomic replacement.
- Exercise independent xorriso large-file readback beyond the old quota, repeated physical expansion, cancellation and SeaBIOS/OVMF optical boot of reproduced Dell-style geometry.
- Retain the existing ISO/UDF/WIM capabilities, pinned optional wimlib 1.14.5, a single combined x86/x64 ZIP, and native verified Update with graceful TC restart and unchanged associations on supported installations.

## Limits

This is not universal hybrid remastering. Unknown/executable MBR bootstrap, unknown system-area contents, GPT/UDF partition-offset expansion, unmatched CHS, additional partitions and visible files in the relocated suffix remain protected. The partition-offset profile currently uses single-extent regular files; other filesystem profiles have their separate size and validation rules. Recursive directory operations and arbitrary boot-code relocation remain incomplete. Actual Dell vendor media, USB/HDD boot and Secure Boot are not certified. ESD/SWM remain read-only.

## Installation and publication

After publication obtain ISO-WCX-v0.21.8.zip from https://github.com/sgennadi/ISO-WCX/releases/latest. Verify SHA256SUMS.txt and publisher signature where applicable. SHA-256 alone verifies integrity, not publisher identity. Earlier releases remain immutable. Signed publication or separate explicit v0.21.8-specific unsigned authorization is required by the protected workflow. Prior release authorization is not carried forward.
