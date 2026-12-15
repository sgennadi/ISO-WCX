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
