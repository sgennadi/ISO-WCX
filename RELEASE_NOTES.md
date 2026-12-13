# ISO-WCX v0.21.7 — Partition-offset ISO editing and bounded expansion

Stable candidate; publish only after exact-source release gates succeed.

## Changes

- Extend the validated offset-16 MBR RRIP/Joliet writer: regular-file F5 creation and replacement, payload relocation and Delete in all four literal filesystem views.
- Support single empty-directory F7 and removal, path-table growth/relocation and add-only F5 directory allocation growth.
- Preserve retired sectors while finding a new contiguous zero suffix for repeated edits.
- Support physical image growth of up to 256 MiB per transaction only for a single terminal MBR ISO partition with four equal physical volume ends, a recognized CHS profile and no executable/unknown bootstrap.
- Validate the complete write overlay and reparse all four namespace mappings before atomic replacement. Retain boot resources and unrelated partitions.
- Test the TC SubPath and directory DeleteList ABI, and distinguish invalid path components without logging private names.
- Retain pinned optional wimlib 1.14.5 and the single installable ZIP containing both native WCX architectures. Native verified Update introduced in v0.21.6 remains the supported upgrade route; customized or unverified installations use explicit ZIP/INF fallback. Signing pins and association protections remain enforced.

## Limits

Appended-ESP layouts, including the scaled Dell geometry, support the previously validated bounded edits only. Moving ESP, physical expansion with independent partitions, arbitrary remastering, recursive directory deletion and combined topology changes with directory relocation are not supported in this release profile. Original Dell T560 media, USB/HDD boot and Secure Boot are not certified. ESD/SWM remain read-only. Automatic recovery after every installer process or the machine terminates remains unfinished.

## Installation and publication

After publication obtain ISO-WCX-v0.21.7.zip from https://github.com/sgennadi/ISO-WCX/releases/latest. Verify SHA256SUMS.txt and publisher signature where applicable. SHA-256 alone verifies integrity, not publisher identity. Earlier releases remain immutable. Signed publication or explicit v0.21.7-specific unsigned authorization is required by the protected workflow. The maintainer-requested automatic path is limited to v0.21.7 and retains the exact-source, key, artifact and protected-environment checks.
