#!/usr/bin/env python3
"""Initialize an encrypted P-256 release key on an offline maintainer machine."""
import argparse
import getpass
import os
from pathlib import Path
import sys
import warnings

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec


def initialize(directory, password):
    if not 16 <= len(password) <= 1023:
        raise ValueError("passphrase must contain 16 to 1023 UTF-8 bytes")
    directory = Path(directory).resolve()
    if any((parent / ".git").exists() for parent in (directory, *directory.parents)):
        raise ValueError("key directory must be outside Git working trees")
    if not directory.parent.is_dir():
        raise ValueError("parent directory must already exist")
    # Refuse existing output directories and files. The operator must choose
    # a trusted private parent, not a shared, synced, or repository directory.
    key = ec.generate_private_key(ec.SECP256R1())
    public = key.public_key()
    pin = public.public_bytes(serialization.Encoding.X962,
                              serialization.PublicFormat.UncompressedPoint)[1:].hex()
    files = {
        "release-key.pem": key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.BestAvailableEncryption(password)),
        "release-public.pem": public.public_bytes(
            serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo),
        "release-public-hex.txt": (pin + "\n").encode("ascii"),
    }
    directory.mkdir(mode=0o700, exist_ok=False)
    created = []
    try:
        for name, data in files.items():
            path = directory / name
            flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)
            fd = os.open(path, flags, 0o600)
            created.append(path)
            with os.fdopen(fd, "wb") as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
    except OSError:
        # Remove only the files this invocation created. Never overwrite an
        # existing key or remove unrelated files, even after a partial error.
        for path in reversed(created):
            try:
                path.unlink()
            except OSError:
                pass
        try:
            directory.rmdir()
        except OSError:
            pass
        raise
    return pin


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, required=True,
                        help="new private offline directory outside any Git worktree")
    args = parser.parse_args()
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            password = getpass.getpass("New signing key passphrase: ").encode("utf-8")
            confirm = getpass.getpass("Confirm signing key passphrase: ").encode("utf-8")
        if password != confirm:
            raise ValueError("passphrases do not match")
        pin = initialize(args.directory, password)
    except (OSError, ValueError, getpass.GetPassWarning, EOFError, KeyboardInterrupt):
        # Never print exceptions that could contain passphrase or PEM material.
        print("ERROR: key initialization refused; check directory, passphrase and permissions.", file=sys.stderr)
        return 1
    print("Public repository variable ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX:")
    print(pin)
    print("Keep release-key.pem offline. Back up the encrypted key securely.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
