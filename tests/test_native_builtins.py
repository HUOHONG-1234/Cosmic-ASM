"""v14 (T5): native builtin golden tests (migrated from the old builtin suites).

Expectations are native v13 behaviour; each program runs at -O0 and -O2.
"""

from __future__ import annotations

from native_support import check_opt


def _run(source: str, tmp_path, expected: str) -> None:
    r = check_opt(source, tmp_path=tmp_path)
    assert r.returncode == 0, r.stderr
    assert r.stdout.replace("\r\n", "\n") == expected


def test_math_builtins(tmp_path):
    _run(
        "print(sqrt(16))\nprint(abs(-7))\nprint(floor(2.9))\nprint(clamp(10, 0, 5))\n"
        "print(gcd(48, 18))\nprint(min([4, 2, 9]))\nprint(max([4, 2, 9]))\n",
        tmp_path, "4\n7\n2\n5\n6\n2\n9\n")


def test_text_builtins(tmp_path):
    _run(
        'print(strlen("abcd"))\nprint(substr_bytes("宇宙x", 0, 3))\nprint(upper("aBc"))\n'
        'print(lower("AbC"))\nprint(trim("  x  "))\nprint(find("abc", "b"))\n'
        'print(replace("a-b-a", "a", "x"))\nprint(starts_with("hello", "he"))\n'
        'print(ends_with("hello", "lo"))\nprint(contains_text("hello", "ell"))\n'
        'print(chr(65))\nprint(ord("A"))\nprint(repeat_text("ab", 3))\n'
        'print(pad_left("7", 3, "0"))\nprint(to_text(42))\nprint(to_number("42"))\n'
        'print(text_join([1, 2, 3], ","))\nprint(field("a:b:c", ":", 2))\n'
        'print(line_count("a\\nb\\nc"))\n',
        tmp_path, "4\n宇\nABC\nabc\nx\n1\nx-b-x\n1\n1\n1\nA\n65\nababab\n007\n42\n42\n1,2,3\nb\n3\n")


def test_array_builtins(tmp_path):
    _run(
        "print(array_len([1, 2, 3]))\nprint(array_at([1, 2, 3], 1))\n"
        "print(array_sum([1, 2, 3, 4]))\n"
        "function demo()\n{\n    let a = array_fill(3, 7)\n"
        "    set a = array_set(a, 1, 5)\n    return array_sum(a)\n}\nprint(demo())\n"
        "print(array_sum(array_push([1, 2], 3)))\n",
        tmp_path, "3\n2\n10\n19\n6\n")


def test_bytes_builtins(tmp_path):
    _run(
        'function demo()\n{\n    let b = bytes_from_str("hi")\n'
        "    let n = bytes_len(b)\n    let c = bytes_get(b, 0)\n"
        "    let buf = bytes_alloc(4)\n    let w = bytes_write_u32(buf, 0, 305419896)\n"
        "    let u = bytes_to_u32(buf, 0)\n"
        "    return text_join([n, c, u, bytes_len(buf)], \":\")\n}\nprint(demo())\n"
        'print(str_from_bytes(bytes_from_str("cosmos")))\n'
        'print(hex_encode("abc"))\nprint(str_from_bytes(hex_decode("6869")))\n'
        'print(base64_encode("hi"))\nprint(crc32("123456789"))\n',
        tmp_path, "2:104:305419896:4\ncosmos\n616263\nhi\naGk=\n3421780262\n")


def test_bytes_append_bytes_self_alias(tmp_path):
    _run(
        'var b = bytes_from_str("ab")\n'
        "var r = bytes_append_bytes(b, b)\n"
        "var r2 = bytes_append_bytes(b, b)\n"
        "print(<str_from_bytes(b)>)\nprint(<bytes_len(b)>)\n",
        tmp_path, "abababab\n8\n")


def test_bytes_append_slice_self_alias(tmp_path):
    _run(
        'var b = bytes_from_str("ab")\n'
        "var r = bytes_append_slice(b, b, 0, 2)\n"
        "print(<str_from_bytes(b)>)\nprint(<bytes_len(b)>)\n",
        tmp_path, "abab\n4\n")


def test_global_hash_rehash_and_lookup(tmp_path):
    lines = [f"var g{i} = {i}" for i in range(80)]
    lines.append("print({g0} + {g79})")
    source = "\n".join(lines) + "\n"
    _run(source, tmp_path, "79\n")


def test_crypto_builtins_golden(tmp_path):
    _run(
        'print(sha256_hex("abc"))\nprint(sha256_hex(""))\n'
        'print(hmac_sha256_hex("Jefe", "what do ya want for nothing?"))\n',
        tmp_path,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843\n")


def test_builtin_error_keeps_runtime_failure(tmp_path):
    src = 'print(bytes_get(bytes_from_str("a"), 9))\n'
    r = check_opt(src, tmp_path=tmp_path, name="err.cos", levels=(0, 2))
    assert r.returncode != 0
