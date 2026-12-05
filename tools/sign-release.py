#!/usr/bin/env python3
"""Offline ISO-WCX release signing. Requires Python cryptography; no WCX dependency."""
import argparse
import getpass
import hashlib
import hmac
import re
import sys
from pathlib import Path

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils


def verified_manifest(folder, tag):
    if not re.fullmatch(r"v[0-9]{1,7}\.[0-9]{1,7}\.[0-9]{1,7}", tag):
        raise ValueError("invalid Stable release tag")
    filename = f"ISO-WCX-{tag}.zip"
    with (folder / "SHA256SUMS.txt").open("rb") as stream:
        manifest = stream.read(16385)
    pattern = rb"([0-9a-fA-F]{64}) [ *]" + re.escape(filename.encode("ascii")) + rb"\r?\n?"
    match = re.fullmatch(pattern, manifest)
    if not match or len(manifest) > 16384:
        raise ValueError("expected exactly one checksum for the requested Stable ZIP")
    with (folder / filename).open("rb") as stream:
        actual = hashlib.file_digest(stream, "sha256").hexdigest().encode("ascii")
    if not hmac.compare_digest(actual, match[1].lower()):
        raise ValueError("ZIP SHA-256 mismatch")
    return manifest


def pinned_key(text):
    if not re.fullmatch(r"[0-9a-fA-F]{128}", text):
        raise ValueError("pinned P-256 public key must be 128 hex digits")
    return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), b"\x04" + bytes.fromhex(text))


def public_xy(key):
    return key.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)[1:]


def verify(manifest, raw_signature, key):
    if len(raw_signature) != 64:
        raise ValueError("signature must be exactly 64 raw bytes")
    r = int.from_bytes(raw_signature[:32], "big")
    s = int.from_bytes(raw_signature[32:], "big")
    key.verify(utils.encode_dss_signature(r, s), manifest, ec.ECDSA(hashes.SHA256()))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("sign", "verify"))
    parser.add_argument("--directory", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--public-key-hex", required=True)
    parser.add_argument("--private-key", type=Path, help="PEM file outside the repository (sign only)")
    parser.add_argument("--encrypted-key", action="store_true", help="prompt securely for PEM password")
    args = parser.parse_args(argv)
    if (args.mode == "sign") != bool(args.private_key) or (args.encrypted_key and args.mode != "sign"):
        parser.error("private key is required only for signing; encrypted-key is sign only")
    try:
        key = pinned_key(args.public_key_hex)
        manifest = verified_manifest(args.directory, args.tag)
        signature_path = args.directory / "SHA256SUMS.txt.sig"
        if args.mode == "sign":
            password = getpass.getpass("Signing key password: ").encode() if args.encrypted_key else None
            private = serialization.load_pem_private_key(args.private_key.read_bytes(), password=password)
            if not isinstance(private, ec.EllipticCurvePrivateKey) or not isinstance(private.curve, ec.SECP256R1):
                raise ValueError("signing key must be ECDSA P-256")
            if not hmac.compare_digest(public_xy(private.public_key()), public_xy(key)):
                raise ValueError("signing key does not match pinned release key")
            r, s = utils.decode_dss_signature(private.sign(manifest, ec.ECDSA(hashes.SHA256())))
            signature = r.to_bytes(32, "big") + s.to_bytes(32, "big")
            verify(manifest, signature, key)
            with signature_path.open("xb") as stream:
                stream.write(signature)
        else:
            with signature_path.open("rb") as stream:
                verify(manifest, stream.read(65), key)
    except InvalidSignature:
        print("ERROR: invalid release signature", file=sys.stderr)
        return 1
    except (OSError, ValueError, TypeError):
        print("ERROR: signing/verification refused (invalid key, tag, archive, manifest, or signature file)", file=sys.stderr)
        return 1
    print(f"PASS: {args.mode} {args.tag}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
