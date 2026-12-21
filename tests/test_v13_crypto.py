"""v13 (5.0.0 / Lynx) native cryptography tests.

The new cryptographic primitives are implemented once in native/crypto (C99)
and exposed as VM builtins (VM, JIT, AOT runtime and the embeddable library all
link the same sources).  The Python reference interpreter does not implement
them; these tests execute the native `cosmic` CLI and check standard test
vectors (FIPS 180-4/202, RFC 4231/5869/7748/8032/7914/8439, NIST GCM) plus
round-trip / tamper-detection behaviour.
"""

from __future__ import annotations

import hashlib
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
_NATIVE = _REPO_ROOT / "native" / "build" / ("cosmic.exe" if os.name == "nt" else "cosmic")


def bytes_decl(name: str, hexdata: str) -> str:
    data = bytes.fromhex(hexdata)
    return f"bytes {name} = [" + ", ".join(str(byte) for byte in data) + "]\n"


def print_expr(expression: str, suffix: str = "") -> str:
    return (
        f"math_run {expression} = ?{suffix}\n"
        "if up = (ok) goto (push ({out} = {(in = up}))\n"
        "print (<{out}>)\n"
    )


@unittest.skipUnless(_NATIVE.is_file(), "native toolchain not built")
class NativeCryptoVectorTests(unittest.TestCase):
    maxDiff = None

    def run_source(self, source: str) -> subprocess.CompletedProcess[bytes]:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "program.cos"
            path.write_text(source, encoding="utf-8")
            return subprocess.run(
                [str(_NATIVE), "run", str(path)],
                capture_output=True, cwd=_REPO_ROOT, timeout=180,
            )

    def run_ok(self, source: str) -> str:
        completed = self.run_source(source)
        self.assertEqual(
            completed.returncode, 0,
            completed.stderr.decode("utf-8", "replace"),
        )
        return completed.stdout.decode("utf-8", "replace").replace("\r\n", "\n")

    def assert_fails(self, source: str, needle: str) -> None:
        completed = self.run_source(source)
        self.assertNotEqual(completed.returncode, 0, "expected failure, program succeeded")
        text = (completed.stderr + completed.stdout).decode("utf-8", "replace")
        self.assertIn(needle, text)

    # ---------- hashes ----------
    def test_hash_vectors(self) -> None:
        source = (
            "bytes B = [97, 98, 99]\n"
            + print_expr('sha256_hex("abc")')
            + print_expr("sha256_hex(B)")
            + print_expr('sha512_hex("abc")')
            + print_expr('sha3_256_hex("abc")')
            + print_expr('sha256_hex(sha256("abc"))')
            + print_expr('sha256_hex(sha512("abc"))')
            + print_expr('sha256_hex(sha3_256("abc"))')
        )
        expected = "\n".join([
            hashlib.sha256(b"abc").hexdigest(),
            hashlib.sha256(b"abc").hexdigest(),
            hashlib.sha512(b"abc").hexdigest(),
            hashlib.sha3_256(b"abc").hexdigest(),
            hashlib.sha256(hashlib.sha256(b"abc").digest()).hexdigest(),
            hashlib.sha256(hashlib.sha512(b"abc").digest()).hexdigest(),
            hashlib.sha256(hashlib.sha3_256(b"abc").digest()).hexdigest(),
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    # ---------- MAC / KDF ----------
    def test_hmac_hkdf_pbkdf2(self) -> None:
        source = (
            print_expr('hmac_sha256_hex("Jefe", "what do ya want for nothing?")')
            + 'bytes KEY = [74, 101, 102, 101]\n'
            + 'bytes TAG = hmac_sha256(KEY, "what do ya want for nothing?")\n'
            + print_expr('hmac_sha256_verify(KEY, "what do ya want for nothing?", TAG)', " -int64")
            + print_expr('hmac_sha256_verify(KEY, "tampered", TAG)', " -int64")
            + print_expr('sha256_hex(hkdf_sha256("secret", "salt", "info", 32))')
            + print_expr('sha256_hex(pbkdf2_sha256("password", "salt", 2, 32))')
        )
        expected = "\n".join([
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
            "1",
            "0",
            "e1f9ee58d1b8a0659d10704e55d62be4fcd2505e4e384d5e07f7798b16eca75e",
            "94adb526e3099f8e3313ace7909b0394e2c30f23bdd6bf98dda931b0c479ab00",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_kdf_parameter_validation(self) -> None:
        self.assert_fails("math_run bytes_len(pbkdf2_sha256(\"x\", \"y\", 0, 32)) = ? -int64\n", "iterations")
        self.assert_fails("math_run bytes_len(pbkdf2_sha256(\"x\", \"y\", 1, 0)) = ? -int64\n", "dklen")
        self.assert_fails("math_run bytes_len(hkdf_sha256(\"x\", \"y\", \"z\", 8161)) = ? -int64\n", "hkdf_sha256")

    # ---------- AEAD ----------
    def test_chacha20_poly1305_vector_and_roundtrip(self) -> None:
        key = "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"
        nonce = "070000004041424344454647"
        aad = "50515253c0c1c2c3c4c5c6c7"
        pt = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."
        ct_tag = bytes.fromhex(
            "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
            "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
            "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
            "3ff4def08e4b7a9de576d26586cec64b6116"
            "1ae10b594f09e26a7e902ecbd0600691"
        )
        source = (
            bytes_decl("KEY", key)
            + bytes_decl("NONCE", nonce)
            + bytes_decl("AAD", aad)
            + f"bytes PT = [" + ", ".join(str(b) for b in pt) + "]\n"
            + "bytes CT = chacha20_poly1305_encrypt(KEY, NONCE, AAD, PT)\n"
            + print_expr("sha256_hex(CT)")
            + print_expr("bytes_len(CT)", " -int64")
            + "bytes OUT = chacha20_poly1305_decrypt(KEY, NONCE, AAD, CT)\n"
            + print_expr("ct_equal_bytes(PT, OUT)", " -int64")
        )
        expected = "\n".join([
            hashlib.sha256(ct_tag).hexdigest(),
            str(len(pt) + 16),
            "1",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_aead_tamper_detection(self) -> None:
        key = "feffe9928665731c6d6a8f9467308308"
        nonce = "cafebabefacedbaddecaf888"
        aad = "feedfacedeadbeeffeedfacedeadbeefabaddad2"
        plaintext = (
            "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39"
        )
        tampered = (
            bytes_decl("KEY", key)
            + bytes_decl("NONCE", nonce)
            + bytes_decl("AAD", aad)
            + bytes_decl("PT", plaintext)
            + "bytes CT = aes128_gcm_encrypt(KEY, NONCE, AAD, PT)\n"
            + "bytes_set(CT, 3, 0)\n"
            + "bytes OUT = aes128_gcm_decrypt(KEY, NONCE, AAD, CT)\n"
        )
        self.assert_fails(tampered, "authentication failed")

        # wrong AAD must also fail
        wrong_aad = (
            bytes_decl("KEY", key)
            + bytes_decl("NONCE", nonce)
            + bytes_decl("AAD", aad)
            + bytes_decl("PT", plaintext)
            + "bytes CT = aes128_gcm_encrypt(KEY, NONCE, AAD, PT)\n"
            + "bytes_set(AAD, 0, 0)\n"
            + "bytes OUT = aes128_gcm_decrypt(KEY, NONCE, AAD, CT)\n"
        )
        self.assert_fails(wrong_aad, "authentication failed")

        # truncated ciphertext (shorter than the tag) must fail
        truncated = (
            bytes_decl("KEY", key)
            + bytes_decl("NONCE", nonce)
            + bytes_decl("AAD", aad)
            + bytes_decl("PT", plaintext)
            + "bytes CT = aes128_gcm_encrypt(KEY, NONCE, AAD, PT)\n"
            + "bytes SMALL = bytes_slice(CT, 0, 8)\n"
            + "bytes OUT = aes128_gcm_decrypt(KEY, NONCE, AAD, SMALL)\n"
        )
        self.assert_fails(truncated, "truncated")

    def test_aes256_gcm_nist_vector_and_xchacha_roundtrip(self) -> None:
        key = "feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308"
        nonce = "cafebabefacedbaddecaf888"
        aad = "feedfacedeadbeeffeedfacedeadbeefabaddad2"
        pt = (
            "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39"
        )
        ct_tag = bytes.fromhex(
            "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1a"
            "a8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662"
            "76fc6ece0f4e1768cddf8853bb2d551b"
        )
        source = (
            bytes_decl("KEY", key)
            + bytes_decl("NONCE", nonce)
            + bytes_decl("AAD", aad)
            + bytes_decl("PT", pt)
            + "bytes CT = aes256_gcm_encrypt(KEY, NONCE, AAD, PT)\n"
            + print_expr("sha256_hex(CT)")
            + "bytes OUT = aes256_gcm_decrypt(KEY, NONCE, AAD, CT)\n"
            + print_expr("ct_equal_bytes(PT, OUT)", " -int64")
            + bytes_decl("XKEY", "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f")
            + bytes_decl("XNONCE", "404142434445464748494a4b4c4d4e4f5051525354555657")
            + "bytes XCT = xchacha20_poly1305_encrypt(XKEY, XNONCE, AAD, PT)\n"
            + "bytes XOUT = xchacha20_poly1305_decrypt(XKEY, XNONCE, AAD, XCT)\n"
            + print_expr("ct_equal_bytes(PT, XOUT)", " -int64")
        )
        expected = "\n".join([
            hashlib.sha256(ct_tag).hexdigest(),
            "1",
            "1",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_aead_wrong_key_and_nonce_lengths(self) -> None:
        self.assert_fails(
            'bytes NONCE = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]\n'
            'bytes K = [1, 2, 3]\n'
            'bytes E = bytes_alloc(0)\n'
            'bytes C = chacha20_poly1305_encrypt(K, NONCE, E, E)\n',
            "32-byte key",
        )
        self.assert_fails(
            'bytes KEY = random_bytes(32)\n'
            'bytes E = bytes_alloc(0)\n'
            'bytes C = aes128_gcm_encrypt(KEY, random_bytes(12), E, E)\n',
            "16-byte key",
        )
        self.assert_fails(
            'bytes KEY = random_bytes(32)\n'
            'bytes E = bytes_alloc(0)\n'
            'bytes C = chacha20_poly1305_encrypt(KEY, random_bytes(24), E, E)\n',
            "12-byte nonce",
        )

    # ---------- curve25519 ----------
    def test_x25519_vectors(self) -> None:
        source = (
            bytes_decl("ALICE", "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a")
            + bytes_decl("BOB", "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb")
            + print_expr("sha256_hex(x25519_base(ALICE))")
            + print_expr("sha256_hex(x25519_base(BOB))")
            + "bytes APUB = x25519_base(ALICE)\n"
            + "bytes BPUB = x25519_base(BOB)\n"
            + "bytes S1 = x25519(ALICE, BPUB)\n"
            + "bytes S2 = x25519(BOB, APUB)\n"
            + print_expr("sha256_hex(S1)")
            + print_expr("ct_equal_bytes(S1, S2)", " -int64")
        )
        expected = "\n".join([
            hashlib.sha256(bytes.fromhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")).hexdigest(),
            hashlib.sha256(bytes.fromhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")).hexdigest(),
            hashlib.sha256(bytes.fromhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742")).hexdigest(),
            "1",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_ed25519_rfc8032_vectors(self) -> None:
        source = (
            bytes_decl("SEED", "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
            + "bytes PUB = ed25519_public(SEED)\n"
            + print_expr("sha256_hex(PUB)")
            + 'bytes SIG = ed25519_sign(SEED, "")\n'
            + print_expr("sha256_hex(SIG)")
            + print_expr('ed25519_verify(PUB, "", SIG)', " -int64")
            + print_expr('ed25519_verify(PUB, "x", SIG)', " -int64")
            + bytes_decl("SEED2", "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")
            + "bytes PUB2 = ed25519_public(SEED2)\n"
            + print_expr("sha256_hex(PUB2)")
            + "bytes MSG2 = [114]\n"
            + "bytes SIG2 = ed25519_sign(SEED2, MSG2)\n"
            + print_expr("sha256_hex(SIG2)")
            + print_expr("ed25519_verify(PUB2, MSG2, SIG2)", " -int64")
        )
        expected = "\n".join([
            hashlib.sha256(bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")).hexdigest(),
            "a99e560bf0a0bbf8566a5a13200f1348301b6f691644d95b8ea276ae34c429e6",
            "1",
            "0",
            hashlib.sha256(bytes.fromhex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c")).hexdigest(),
            hashlib.sha256(bytes.fromhex(
                "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
            )).hexdigest(),
            "1",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_ed25519_wrong_lengths_fail(self) -> None:
        self.assert_fails(
            "bytes SEED = [1, 2, 3]\nbytes P = ed25519_public(SEED)\n",
            "32-byte seed",
        )
        self.assert_fails(
            "bytes P = random_bytes(32)\nbytes S = random_bytes(63)\n"
            'math_run ed25519_verify(P, "m", S) = ? -int64\n',
            "64-byte signature",
        )

    # ---------- scrypt ----------
    def test_scrypt_vector(self) -> None:
        source = (
            "bytes DK = scrypt(\"\", \"\", 16, 1, 1, 32)\n"
            + print_expr("sha256_hex(DK)")
            + "bytes DK2 = scrypt(\"password\", \"NaCl\", 1024, 8, 1, 16)\n"
            + print_expr("bytes_len(DK2)", " -int64")
        )
        expected = "\n".join([
            "51c3f1493dbe4056acbe04cbf1e685f347378d8bf10e3262db37a6e3625f9cd5",
            "16",
        ]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_scrypt_invalid_parameters_fail(self) -> None:
        self.assert_fails('bytes DK = scrypt("", "", 3, 1, 1, 16)\n', "out of range")
        self.assert_fails('bytes DK = scrypt("", "", 16, 0, 1, 16)\n', "out of range")
        self.assert_fails('bytes DK = scrypt("", "", 16, 1, 1, 0)\n', "out of range")

    # ---------- RNG / side-channel helpers ----------
    def test_random_builtins_use_csprng(self) -> None:
        source = (
            "bytes R1 = random_bytes(16)\n"
            "bytes R2 = random_bytes(16)\n"
            + print_expr("bytes_len(R1)", " -int64")
            + print_expr("ct_equal_bytes(R1, R2)", " -int64")
            + print_expr("random_secure(5, 5)", " -int64")
            + print_expr("random_secure(1, 6)", " -int64")
        )
        lines = self.run_ok(source).splitlines()
        self.assertEqual(lines[0], "16")
        self.assertEqual(lines[1], "0")
        self.assertEqual(lines[2], "5")
        self.assertTrue(1 <= int(lines[3]) <= 6)
        self.assert_fails("math_run random_secure(5, 1) = ? -int64\n", "min")
        self.assert_fails("math_run random_secure(0, 9007199254740992) = ? -int64\n", "2^53")

    def test_ct_helpers_and_secure_zero(self) -> None:
        source = (
            print_expr('ct_equal_text("abc", "abc")', " -int64")
            + print_expr('ct_equal_text("abc", "abd")', " -int64")
            + "bytes ABC = [97, 98, 99]\n"
            + "bytes ABD = [97, 98, 100]\n"
            + print_expr("ct_equal_bytes(ABC, ABC)", " -int64")
            + print_expr("ct_compare_bytes(ABC, ABD)", " -int64")
            + print_expr("ct_compare_bytes(ABD, ABC)", " -int64")
            + print_expr("ct_compare_bytes(ABC, ABC)", " -int64")
            + print_expr("ct_select(1, 10, 20)", " -int64")
            + print_expr("ct_select(0, 10, 20)", " -int64")
            + "bytes B = [1, 2, 3, 4]\n"
            + print_expr("secure_zero(B)", " -int64")
            + print_expr("bytes_get(B, 0)", " -int64")
            + print_expr("bytes_get(B, 3)", " -int64")
        )
        expected = "\n".join(["1", "0", "1", "-1", "1", "0", "10", "20", "4", "0", "0"]) + "\n"
        self.assertEqual(self.run_ok(source), expected)

    def test_kill_force_removes_variable(self) -> None:
        source = (
            'push ({secret} = {"topsecret-value"})\n'
            "kill{secret} -force\n"
            "print (<{secret}>)\n"
            "bytes B = random_bytes(64)\n"
            "kill{B} -force\n"
        )
        completed = self.run_source(source)
        self.assertEqual(completed.returncode, 0, completed.stderr.decode("utf-8", "replace"))
        stdout = completed.stdout.decode("utf-8", "replace")
        self.assertNotIn("topsecret-value", stdout)


if __name__ == "__main__":
    unittest.main()
