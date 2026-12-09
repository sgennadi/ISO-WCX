#!/usr/bin/env python3
"""Disposable keys only; tests never provision a production release key."""
import importlib.util
import os
from pathlib import Path
import stat
import sys
import tempfile
import unittest

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

module_path = Path(sys.argv.pop(1)).resolve()
spec = importlib.util.spec_from_file_location("key_init", module_path)
key_init = importlib.util.module_from_spec(spec)
spec.loader.exec_module(key_init)


class KeyInitTests(unittest.TestCase):
    password = b"disposable test password 123456"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)
        self.dest = self.root / "new-key"

    def test_encrypted_key_and_pin(self):
        pin = key_init.initialize(self.dest, self.password)
        self.assertRegex(pin, r"^[0-9a-f]{128}$")
        self.assertEqual((self.dest / "release-public-hex.txt").read_text().strip(), pin)
        data = (self.dest / "release-key.pem").read_bytes()
        self.assertTrue(data.startswith(b"-----BEGIN ENCRYPTED PRIVATE KEY-----"))
        with self.assertRaises((TypeError, ValueError)):
            serialization.load_pem_private_key(data, password=None)
        with self.assertRaises(ValueError):
            serialization.load_pem_private_key(data, password=b"wrong password")
        private = serialization.load_pem_private_key(data, password=self.password)
        public = serialization.load_pem_public_key((self.dest / "release-public.pem").read_bytes())
        self.assertIsInstance(private.curve, ec.SECP256R1)
        actual_pin = public.public_bytes(serialization.Encoding.X962,
                                       serialization.PublicFormat.UncompressedPoint)[1:].hex()
        self.assertEqual(pin, actual_pin)
        public.verify(private.sign(b"test manifest", ec.ECDSA(hashes.SHA256())),
                      b"test manifest", ec.ECDSA(hashes.SHA256()))
        if os.name == "posix":
            self.assertEqual(stat.S_IMODE(self.dest.stat().st_mode) & 0o077, 0)
            for path in self.dest.iterdir():
                self.assertEqual(stat.S_IMODE(path.stat().st_mode) & 0o077, 0)

    def test_no_overwrite(self):
        key_init.initialize(self.dest, self.password)
        before = {p.name: p.read_bytes() for p in self.dest.iterdir()}
        with self.assertRaises(FileExistsError):
            key_init.initialize(self.dest, self.password)
        self.assertEqual(before, {p.name: p.read_bytes() for p in self.dest.iterdir()})

    def test_refuse_existing_empty_directory(self):
        self.dest.mkdir()
        with self.assertRaises(FileExistsError):
            key_init.initialize(self.dest, self.password)
        self.assertEqual(list(self.dest.iterdir()), [])

    def test_refuse_git_worktree(self):
        (self.root / ".git").mkdir()
        with self.assertRaises(ValueError):
            key_init.initialize(self.dest, self.password)
        self.assertFalse(self.dest.exists())

    def test_refuse_short_password(self):
        with self.assertRaises(ValueError):
            key_init.initialize(self.dest, b"short")
        self.assertFalse(self.dest.exists())

    def test_missing_parent(self):
        with self.assertRaises(ValueError):
            key_init.initialize(self.dest / "key", self.password)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
