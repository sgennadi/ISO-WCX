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

## Narrow GRUB2 executable-MBR growth candidate

Baseline CI 49523849281 / job 152470131809 reproduced the field refusal
and booted the original in SeaBIOS and OVMF as optical media and disk.
Ubuntu grub-pc-bin 2.12-1ubuntu7.3 supplied the template; its immutable
432-byte SHA-256 is fd0ea3596eddaf552456c8ee823e108c4bc16d1effbab9654626c3ed3cf62476.
Only that code identity is currently admitted. The MBR absolute pointer,
first BIOS catalog entry, unique protected contiguous BIOS image and
single diskboot block-list run are separately checked; the whole run
must remain before the ESP. The rest of the reserved system area must
still be zero. Existing four-view, geometry, byte-overlay, transaction
and rollback checks remain mandatory. The BIOS image, MBR code/pointers
and all suffix bytes are preserved, not regenerated. A template match is
not a general proof of arbitrary GRUB scripts or an authenticity check.

The new positive CI performs two physical expansions and checks all
four boot modes after each, plus negative cases for unknown bootstrap,
wrong absolute addresses, extra/unbounded block lists and nonzero
reserved area. The report exposes the normalized MBR prefix digest to
identify other vendor templates without exporting executable bytes.
Actual Dell media, Secure Boot, other GRUB versions, other block-list
layouts and unrecognized reserved-area data remain unverified. New CI
must pass before the profile is merged or published.

Format documentation: https://manpages.debian.org/bookworm/xorriso/xorriso.1.en.html
(grub2_mbr and grub2_boot_info). No GRUB implementation bytes are copied
into ISO-WCX; the profile records only a digest and format constraints.
