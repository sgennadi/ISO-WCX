# Read-only boot-layout inspection

The native Image Structure report now distinguishes MBR bootstrap
content, reserved system-area content, each partition's CHS and LBA
geometry, active BIOS/UEFI catalog entries, visible boot file ownership
and a hidden EFI partition with matching physical start.

For a uniquely listed, single-extent BIOS boot file the report can
inspect the Boot Info Table's PVD and boot-file addresses, exact file
length, reserved bytes and 32-bit word-sum checksum. It reads at most
64 MiB of boot file data for this diagnostic, using bounded memory;
a larger candidate is reported as unverified rather than invalid.
It also checks the separate GRUB2 absolute-address convention. A
filename or address match is a hint, not proof of a loader's identity.
A corrupted catalog checksum prevents traversal. Catalog sections
must fit the first catalog sector. Unknown extensions are reported.

The report never writes, patches boot code, or grants write permission.
It does not certify bootability, USB/HDD boot, Secure Boot, GPT
integrity, or a complete FAT filesystem. The native transaction
writer and independent boot tests remain separate acceptance gates.

Reference formats (public documentation, independent implementation):
- https://manpages.debian.org/bookworm/xorriso/xorriso.1.en.html
  (boot_info_table, grub2_boot_info, platform_id)
- https://linux.die.net/man/1/genisoimage
  (El Torito Boot Information Table)

Regression: matching and corrupted BIT checksums and addresses,
GRUB2 convention, BIOS/UEFI entries, adjacent ESP reference,
malformed catalog sections, invalid validation checksum, and
byte-for-byte read-only verification.

The boot-file ownership probe uses the independent literal ISO namespace
without the synthetic `boot.images` panel views. Those views may describe
the same boot load address as a real ISO file, but must not count as a
second physical owner. Actual directory aliases remain ambiguous. Header
reads use exact field lengths and never rely on bytes beyond the file.

## Field refusal on 15 December 2026

The v0.21.8 appended-ESP growth route refuses a nonzero MBR bootstrap
or reserved system area, even when the four-view/adjacent ESP geometry
is otherwise eligible. Split the diagnostic to identify the exact range.
The earlier T560 report lists boot/x86_64/loader/boot_hybrid.img (512 bytes)
and eltorito.img, suggesting a GRUB2 mastering profile, not proving its
executable identity. The real vendor ISO has not been tested.

The dedicated GRUB2 fixture is independently mastered with the installed
GRUB boot_hybrid.img, xorriso --grub2-mbr and --grub2-boot-info, a FAT
appended ESP and the Dell-style descriptor ends. It reports package and
mastered bootstrap digests and validates both documented pointers. It
requires SeaBIOS and OVMF optical and disk boots of the original and a
byte-exact transactional refusal on physical growth. This is a baseline
for a future narrow writer profile, not a fix to the executable-MBR
expansion limitation. Do not authorize arbitrary boot code or infer a
trusted executable solely from matching self-reported image contents.
No GRUB code or extra runtime dependency is distributed.
