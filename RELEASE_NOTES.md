# ISO-WCX v0.21.4 — Hybrid ISO and Update

Candidate preparation, not a published release. Integrate PR #125 and complete the full release matrix and exact Total Commander acceptance before publication.

## Candidate scope

- Bounded existing-file updates in validated partition-offset Rock Ridge/Joliet layouts, preserving directory views, boot regions and unrelated data.
- Explicit unprovisioned updater downloads with HTTPS, SHA-256 integrity checking and separate installation consent. Configured signing keys still require valid signatures.
- Retain pinned optional wimlib 1.14.5, native WIMGAPI fallback, combined x86/x64 ZIP, upstream source and notices. No setup EXE, CMD or PS1.
- Retain strict release provenance, package and toolchain checks.

The bounded growth and descriptor diagnostics in PR #125 require integrated CI. General sector allocation and namespace editing on partition-offset hybrids, exact Dell T560 media, USB/HDD boot and Secure Boot are not certified.

## Installation

Once published, obtain ISO-WCX-v0.21.4.zip and SHA256SUMS.txt from https://github.com/sgennadi/ISO-WCX/releases/latest. Verify the checksum and, for signed releases, the signature using an independently trusted public key. SHA-256 alone provides integrity, not publisher authentication. The v0.21.3-only unsigned exception does not authorize another unsigned release. Open the verified ZIP in Total Commander, confirm installation and restart TC.
