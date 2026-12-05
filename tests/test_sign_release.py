#!/usr/bin/env python3
"""Offline release signer tests; ephemeral keys only."""
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

SCRIPT = Path(sys.argv[1])
TAG = 'v0.21.2'
NAME = f'ISO-WCX-{TAG}.zip'
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    def make_key(curve, name):
        private = ec.generate_private_key(curve)
        path = root / name
        path.write_bytes(private.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        public = private.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)[1:].hex()
        return path, public
    key, pub = make_key(ec.SECP256R1(), 'key.pem')
    wrong_key, wrong_pub = make_key(ec.SECP256R1(), 'wrong.pem')
    wrong_curve, _ = make_key(ec.SECP384R1(), 'p384.pem')
    zip_path = root / NAME
    manifest_path = root / 'SHA256SUMS.txt'
    signature_path = root / 'SHA256SUMS.txt.sig'
    payload = b'independent test payload'
    manifest = hashlib.sha256(payload).hexdigest().encode() + b'  ' + NAME.encode() + b'\n'
    zip_path.write_bytes(payload)
    manifest_path.write_bytes(manifest)
    count = 0
    def run(mode, success, label, public=pub, tag=TAG, private=key):
        global count
        cmd = [sys.executable, str(SCRIPT), mode, '--directory', str(root), '--tag', tag, '--public-key-hex', public]
        if mode == 'sign':
            cmd += ['--private-key', str(private)]
        result = subprocess.run(cmd, capture_output=True, check=False)
        assert (result.returncode == 0) == success, (label, result.stdout, result.stderr)
        count += 1
        print('PASS:', label)
    run('sign', False, 'wrong private key', private=wrong_key)
    run('sign', False, 'wrong curve', private=wrong_curve)
    assert not signature_path.exists()
    run('sign', True, 'sign correct manifest')
    sig = signature_path.read_bytes()
    assert len(sig) == 64
    run('verify', True, 'verify raw P-256 signature')
    run('sign', False, 'refuse overwriting signature')
    assert signature_path.read_bytes() == sig
    run('verify', False, 'wrong pinned public key', public=wrong_pub)
    run('verify', False, 'invalid public key encoding', public='0'*128)
    run('verify', False, 'wrong version', tag='v0.21.3')
    zip_path.write_bytes(payload + b'!')
    run('verify', False, 'altered ZIP')
    zip_path.write_bytes(payload)
    manifest_path.write_bytes(manifest.replace(b'\n', b'\r\n'))
    run('verify', False, 'altered manifest exact bytes')
    manifest_path.write_bytes(manifest + manifest)
    run('verify', False, 'duplicate manifest entry')
    manifest_path.write_bytes(manifest)
    signature_path.write_bytes(sig[:-1])
    run('verify', False, 'truncated signature')
    signature_path.write_bytes(sig + b'!')
    run('verify', False, 'oversized signature')
    signature_path.write_bytes(bytes([sig[0] ^ 1]) + sig[1:])
    run('verify', False, 'tampered signature')
    signature_path.write_bytes(sig)
    run('verify', True, 'original signature still valid')
    print(f'{count} tests passed')
