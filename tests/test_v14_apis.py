"""v14 (M3): golden tests for the 119 new builtin APIs (7 categories).

Every API is exercised through the native toolchain at -O0 and -O2.
Text-list APIs (split_text/text_lines/read_lines) and JSON composite
decode results use the documented semantic substitutions: newline-joined
text and canonical compact JSON text respectively.
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import os
import platform
import sys

import pytest

from native_support import check_opt, run_source

TEXT_APIS = [
    "split_text", "trim_left", "trim_right", "reverse_text",
    "is_digit", "is_alpha", "is_alnum", "is_space",
    "utf8_len", "utf8_at", "index_of", "last_index_of",
    "url_encode", "url_decode", "text_lines", "equals_ci",
]
ARRAY_APIS = [
    "array_slice", "array_concat", "array_insert", "array_remove", "array_pop",
    "array_first", "array_last", "array_contains", "array_count", "array_unique",
    "array_range", "array_flatten", "array_zip", "array_enumerate",
    "array_min_index", "array_max_index", "array_product",
    "matrix_identity", "matrix_add", "matrix_sub", "matrix_scale",
    "matrix_trace", "matrix_get", "matrix_set",
]
MATH_APIS = [
    "round", "trunc", "sign", "cbrt", "expm1", "log1p", "asinh", "acosh", "atanh",
    "degrees", "radians", "is_nan", "is_inf", "is_finite", "lerp",
    "random_int", "random_float", "factorial", "comb", "perm", "lcm",
    "is_prime", "next_prime", "mod_inverse",
]
BYTES_APIS = [
    "bytes_write_u64", "bytes_append_u32", "bytes_append_u64", "bytes_find",
    "bytes_contains", "bytes_starts_with", "bytes_ends_with", "bytes_reverse",
    "bytes_xor", "bytes_fill",
]
FS_APIS = [
    "path_join", "path_basename", "path_dirname", "path_extension", "path_stem",
    "path_is_absolute", "read_lines", "append_text", "append_bytes", "copy_file",
    "file_mtime", "file_is_dir", "file_is_file", "temp_dir", "os_name", "arch_name",
]
META_APIS = [
    "type_of", "is_none", "is_int", "is_float", "is_bigint", "is_number",
    "is_text", "is_array", "is_record", "is_bytes", "is_complex",
    "json_encode", "json_decode", "fnv1a32", "fnv1a64", "adler32", "uuid_v4",
]
CRYPTO_APIS = [
    "sha3_512", "sha3_512_hex", "shake128", "shake256",
    "hmac_sha512", "hmac_sha512_hex", "hkdf_sha512", "pbkdf2_sha512",
    "random_hex", "random_u64", "base85_encode", "base85_decode",
]
ALL_APIS = (
    TEXT_APIS + ARRAY_APIS + MATH_APIS + BYTES_APIS
    + FS_APIS + META_APIS + CRYPTO_APIS
)
NO_ARG_APIS = {"random_float", "uuid_v4", "random_u64", "temp_dir", "os_name", "arch_name"}

assert len(ALL_APIS) == 119 and len(set(ALL_APIS)) == 119


def _run(source: str, tmp_path, expected: str, *, args=()) -> None:
    r = check_opt(source, tmp_path=tmp_path, args=args)
    assert r.returncode == 0, r.stderr
    assert r.stdout.replace("\r\n", "\n") == expected


def _err(source: str, tmp_path, needle: str | None = None, *, args=()) -> None:
    r = run_source(source, tmp_path=tmp_path, name="err.cos", args=args)
    assert r.returncode != 0, f"expected failure but succeeded:\n{r.stdout}"
    if needle is not None:
        assert needle in r.stderr, r.stderr


# --------------------------------------------------------------------------
# Text (16)
# --------------------------------------------------------------------------
def test_text_apis(tmp_path):
    src = r'''print(split_text("a,b,c", ","))
print(split_text("abc", ""))
print(trim_left("  x "))
print(trim_right("  x  "))
print(reverse_text("你好ab"))
print(is_digit("123"))
print(is_digit("12a"))
print(is_digit(""))
print(is_alpha("abcXYZ"))
print(is_alpha("abc1"))
print(is_alnum("a1Z"))
print(is_alnum("a-1"))
print(is_space(" \t\r\n"))
print(is_space(" x "))
print(utf8_len("你好"))
print(utf8_at("你好", 1))
print(index_of("abcabc", "bc"))
print(index_of("abcabc", "bc", 3))
print(index_of("abc", ""))
print(last_index_of("abcabc", "bc"))
print(last_index_of("abc", "zz"))
print(url_encode("a b+c/"))
print(url_decode("a%20b+c%2F"))
print(text_lines("a\r\nb\nc"))
print(equals_ci("AbC", "aBc"))
print(equals_ci("AbC", "aBd"))
'''
    expected = """a
b
c
abc
x 
  x
ba好你
1
0
0
1
0
1
0
1
0
2
22909
1
4
0
4
-1
a%20b%2Bc%2F
a b c/
a
b
c
1
0
"""
    _run(src, tmp_path, expected)


def test_text_edge_and_error_paths(tmp_path):
    src = '''print(trim_left(""))
print(trim_right("   "))
print(reverse_text(""))
print(utf8_at("", 0))
'''
    # utf8_at on empty must fail, so test the successful edges separately first.
    _run('print(trim_left(""))\nprint(trim_right("   "))\nprint(reverse_text(""))\n'
         'print(is_digit(""))\nprint(is_space(""))\n',
         tmp_path, "\n\n\n0\n0\n")
    _err(src, tmp_path, "utf8_at index out of range")
    _err('print(utf8_at("a", -1))\n', tmp_path, "utf8_at index out of range")
    _err('print(url_decode("%ZZ"))\n', tmp_path, "invalid percent escape")
    _err('print(url_decode("%2"))\n', tmp_path, "incomplete percent escape")
    _err('print(url_decode("%00"))\n', tmp_path, "NUL byte")


# --------------------------------------------------------------------------
# Array / Matrix (24)
# --------------------------------------------------------------------------
def test_array_and_matrix_apis(tmp_path):
    src = '''var a = [1, 2, 3, 4]
print(text_join(array_slice(a, 1, 2), ","))
print(text_join(array_slice(a, -2, 99), ","))
print(text_join(array_slice(a, 10, 2), ","))
print(text_join(array_concat([1, 2], [3, 4]), ","))
print(text_join(array_insert([1, 2], 1, 9), ","))
print(text_join(array_insert([1, 2], 2, 9), ","))
print(text_join(array_remove([1, 2, 3], 1), ","))
print(text_join(array_pop([1, 2, 3]), ","))
print(array_first([7, 8]))
print(array_last([7, 8]))
print(array_contains([1, 2, 3], 2))
print(array_contains([1, 2, 3], 9))
print(array_count([1, 2, 1, 1], 1))
print(text_join(array_unique([1, 2, 1, 3, 2]), ","))
print(text_join(array_range(1, 7, 2), ","))
print(text_join(array_range(3, 0, -1), ","))
print(text_join(array_range(5, 5), ","))
print(text_join(array_flatten([[1, 2], [3, 4]]), ","))
print(text_join(array_zip([1, 2, 3], [4, 5]), ","))
print(text_join(array_enumerate([5, 6]), ","))
print(array_min_index([4, 2, 2, 8]))
print(array_max_index([4, 8, 8, 2]))
print(array_product([2, 3, 4]))
print(array_product([]))
var M = [[1, 2], [3, 4]]
var I = matrix_identity(2)
print(matrix_rows(I))
print(matrix_cols(I))
print(matrix_get(I, 0, 0))
print(matrix_get(I, 0, 1))
print(matrix_get(I, 1, 1))
print(matrix_trace(I))
print(matrix_trace(matrix_identity(0)))
print(matrix_get(matrix_add(M, M), 1, 1))
print(matrix_get(matrix_sub(M, I), 0, 0))
print(matrix_get(matrix_scale(M, 2), 1, 0))
print(matrix_get(M, 0, 1))
print(matrix_get(matrix_set(M, 0, 1, 9), 0, 1))
print(matrix_get(M, 0, 1))
'''
    expected = """2,3
1,2,3,4

1,2,3,4
1,9,2
1,2,9
1,3
1,2
7
8
1
0
3
1,2,3
1,3,5
3,2,1

1,2,3,4
1,4,2,5
0,5,1,6
1
1
24
1
2
2
1
0
1
2
0
8
0
6
2
9
2
"""
    _run(src, tmp_path, expected)


def test_array_and_matrix_errors(tmp_path):
    cases = [
        ("print(array_pop([]))\n", "array_pop on empty array"),
        ("print(array_first([]))\n", "array_first on empty array"),
        ("print(array_last([]))\n", "array_last on empty array"),
        ("print(array_min_index([]))\n", "array_min_index on empty array"),
        ("print(array_max_index([]))\n", "array_max_index on empty array"),
        ("print(array_insert([1], 2, 9))\n", "array_insert index out of range"),
        ("print(array_remove([1], 1))\n", "array_remove index out of range"),
        ("print(array_range(1, 5, 0))\n", "array_range step must be finite and non-zero"),
        ("print(array_slice(1, 0, 1))\n", "array_slice expects an array argument"),
        ("print(matrix_add([1, 2], [3, 4]))\n", "matrix_add expects a matrix"),
        ("print(matrix_add([[1, 2]], [[1], [2]]))\n", "matrix_add dimensions do not match"),
        ("print(matrix_trace([[1, 2, 3], [4, 5, 6]]))\n", "matrix_trace requires a square matrix"),
        ("print(matrix_get([[1]], 1, 0))\n", "matrix_get index out of range"),
        ("print(matrix_set([[1]], 0, 1, 5))\n", "matrix_set index out of range"),
        ("print(matrix_scale([1, 2], 2))\n", "matrix_scale expects a matrix"),
        ("print(matrix_identity(-1))\n", "matrix_identity size out of range"),
    ]
    for src, needle in cases:
        _err(src, tmp_path, needle)


# --------------------------------------------------------------------------
# Math / Numeric (24)
# --------------------------------------------------------------------------
def test_math_apis(tmp_path):
    src = '''print(round(2.6))
print(round(-2.6))
print(trunc(2.9))
print(trunc(-2.9))
print(sign(5))
print(sign(-5))
print(sign(0))
print(cbrt(27))
print(cbrt(-8))
print(expm1(0))
print(log1p(0))
print(asinh(0))
print(acosh(1))
print(atanh(0))
print(degrees(3.14159265358979323846))
print(degrees(1.5707963267948966))
print(round(radians(180) * 1000000))
print(is_nan(to_number("nan")))
print(is_nan(1.5))
print(is_inf(to_number("inf")))
print(is_inf(to_number("-inf")))
print(is_inf(1))
print(is_finite(1.5))
print(is_finite(to_number("inf")))
print(lerp(10, 20, 0.25))
print(random_int(7, 7))
print(random_int(-3, -3))
print(random_int(0, 10) >= 0)
print(random_int(0, 10) <= 10)
var rf = random_float()
print(rf >= 0)
print(rf < 1)
print(factorial(0))
print(factorial(5))
print(factorial(25))
print(comb(25, 10))
print(perm(5, 2))
print(lcm(12, 18))
print(lcm(0, 9))
print(lcm(-4, 6))
print(is_prime(2))
print(is_prime(1))
print(is_prime(97))
print(is_prime(561))
print(next_prime(2))
print(next_prime(10))
print(next_prime(97))
print(mod_inverse(3, 11))
print(mod_inverse(-3, 11))
'''
    expected = """3
-3
2
-2
1
-1
0
3
-2
0
0
0
0
0
180
90
3141593
1
0
1
1
0
1
0
12.5
7
-3
1
1
1
1
1
120
15511210043330985984000000
3268760
20
36
0
12
1
0
1
0
3
11
101
4
7
"""
    _run(src, tmp_path, expected)


def test_math_errors(tmp_path):
    cases = [
        ("print(factorial(-1))\n", "factorial expects a non-negative integer"),
        ("print(factorial(200001))\n", "factorial argument too large"),
        ("print(comb(2, 3))\n", "comb requires k <= n"),
        ("print(perm(2, 3))\n", "perm requires k <= n"),
        ("print(comb(-1, 0))\n", "comb expects non-negative arguments"),
        ("print(random_int(5, 4))\n", "random_int requires lo <= hi"),
        ("print(mod_inverse(2, 4))\n", "mod_inverse: arguments are not coprime"),
        ("print(mod_inverse(1, 1))\n", "mod_inverse modulus must be > 1"),
        ("print(next_prime(9223372036854775807))\n", "next_prime overflow"),
        ("print(random_float(1))\n", "random_float expects no arguments"),
    ]
    for src, needle in cases:
        _err(src, tmp_path, needle)


# --------------------------------------------------------------------------
# Bytes / Binary (10)
# --------------------------------------------------------------------------
def test_bytes_apis(tmp_path):
    src = '''var buf = bytes_alloc(8)
var w = bytes_write_u64(buf, 0, 81985529216486895)
print(bytes_len(buf))
print(hex_encode(buf))
var b = bytes_alloc(0)
var p1 = bytes_append_u32(b, 305419896)
var p2 = bytes_append_u64(b, 81985529216486895)
print(bytes_len(b))
print(hex_encode(b))
var s = bytes_from_str("hello world")
print(bytes_find(s, "world"))
print(bytes_find(s, "o", 5))
print(bytes_find(s, "zz"))
print(bytes_find(s, ""))
print(bytes_contains(s, "lo w"))
print(bytes_contains(s, "xyz"))
print(bytes_starts_with(s, "hell"))
print(bytes_starts_with(s, "world"))
print(bytes_ends_with(s, "rld"))
print(bytes_ends_with(s, "hello"))
print(str_from_bytes(bytes_reverse(s)))
print(hex_encode(bytes_xor(bytes_from_str("AB"), bytes_from_str("AC"))))
print(hex_encode(bytes_fill(bytes_from_str("abc"), 255)))
print(hex_encode(bytes_fill(bytes_alloc(0), 7)))
'''
    expected = """8
efcdab8967452301
12
78563412efcdab8967452301
6
7
-1
0
1
0
1
0
1
0
dlrow olleh
0001
ffffff

"""
    _run(src, tmp_path, expected)


def test_bytes_errors(tmp_path):
    cases = [
        ('print(bytes_xor("a", "bb"))\n', "bytes_xor requires equal lengths"),
        ('print(bytes_fill("a", 256))\n', "bytes_fill value must be in 0..255"),
        ('print(bytes_fill("a", -1))\n', "bytes_fill value must be in 0..255"),
        ("print(bytes_write_u64(bytes_alloc(4), 0, 1))\n", "bytes_write_u64 offset out of range"),
        ("print(bytes_write_u64(bytes_alloc(8), -1, 1))\n", "bytes_write_u64 offset out of range"),
        ("print(bytes_reverse(123))\n", "bytes_reverse expects bytes or text arguments"),
    ]
    for src, needle in cases:
        _err(src, tmp_path, needle)


# --------------------------------------------------------------------------
# File / Path / OS (16)
# --------------------------------------------------------------------------
def test_fs_apis(tmp_path):
    src = r'''var dir = args_at(0)
print(path_join("a", "b"))
print(path_join("a/", "b"))
print(path_join("a", "/abs"))
print(path_join("", "b"))
print(path_basename("dir/sub/file.txt"))
print(path_basename("dir/sub/"))
print(path_dirname("dir/sub/file.txt"))
print(path_dirname("file.txt"))
print(path_dirname("/file"))
print(path_extension("dir/file.tar.gz"))
print(path_extension("dir/plain"))
print(path_extension(".bashrc"))
print(path_stem("dir/file.tar.gz"))
print(path_stem("dir/plain"))
print(path_stem(".bashrc"))
print(path_is_absolute("/x"))
print(path_is_absolute("rel/x"))
print(path_is_absolute("C:/x"))
var f = path_join(dir, "sample.txt")
var reset = write_text(f, "")
print(append_text(f, "line1\r\n"))
print(append_text(f, "line2\n"))
print(append_bytes(f, bytes_from_str("tail")))
print(read_lines(f))
print(file_is_file(f))
print(file_is_dir(dir))
var cf = path_join(dir, "copy.txt")
print(copy_file(f, cf))
print(file_is_file(cf))
print(file_mtime(f) >= 0)
print(file_mtime(path_join(dir, "missing.txt")) == -1)
print(file_is_file(path_join(dir, "missing.txt")))
print(file_is_dir(path_join(dir, "missing.txt")))
print(strlen(temp_dir()) > 0)
print(os_name())
print(arch_name())
'''
    sep = "\\" if os.name == "nt" else "/"
    expected_os = "windows" if sys.platform.startswith("win") else (
        "macos" if sys.platform == "darwin" else ("linux" if sys.platform.startswith("linux") else "other")
    )
    machine = platform.machine().lower()
    expected_arch = {
        "amd64": "x86_64", "x86_64": "x86_64",
        "arm64": "aarch64", "aarch64": "aarch64",
        "x86": "x86", "i386": "x86", "i686": "x86",
    }.get(machine, "unknown")
    lines = [
        f"a{sep}b",
        "a/b",
        "/abs",
        "b",
        "file.txt",
        "sub",
        "dir/sub",
        ".",
        "/",
        ".gz",
        "",
        "",
        "file.tar",
        "plain",
        ".bashrc",
        "1",
        "0",
        "1",
        "7",
        "6",
        "4",
        "line1",
        "line2",
        "tail",
        "1",
        "1",
        "17",
        "1",
        "1",
        "1",
        "0",
        "0",
        "1",
        expected_os,
        expected_arch,
    ]
    _run(src, tmp_path, "\n".join(lines) + "\n", args=[str(tmp_path)])


def test_fs_errors(tmp_path):
    src_missing = '''var dir = args_at(0)
print(read_lines(path_join(dir, "missing.txt")))
'''
    _err(src_missing, tmp_path, "read_lines: cannot read", args=[str(tmp_path)])
    src_copy = '''var dir = args_at(0)
print(copy_file(path_join(dir, "missing.txt"), path_join(dir, "out.txt")))
'''
    _err(src_copy, tmp_path, "copy_file: cannot read", args=[str(tmp_path)])
    src_append = '''var dir = args_at(0)
var bad = path_join(path_join(dir, "no_such_dir"), "x.txt")
print(append_text(bad, "x"))
'''
    _err(src_append, tmp_path, "append_text: cannot open", args=[str(tmp_path)])
    src_append_b = '''var dir = args_at(0)
var bad = path_join(path_join(dir, "no_such_dir"), "x.bin")
print(append_bytes(bad, "x"))
'''
    _err(src_append_b, tmp_path, "append_bytes: cannot open", args=[str(tmp_path)])


# --------------------------------------------------------------------------
# Meta / JSON / Hash (17)
# --------------------------------------------------------------------------
def test_meta_apis(tmp_path):
    src = '''record P { x, y }
function nothing()
{
    let t = 1
}
function demo()
{
    let p = nothing()
    print(is_none(p))
    print(type_of(p))
    print(json_encode(p))
    print(is_none(1))
    print(type_of(0))
    print(type_of(1.5))
    print(type_of("s"))
    print(type_of([1, 2]))
    print(type_of(P(1, 2)))
    print(type_of(bytes_from_str("x")))
    print(type_of(conj(1)))
    print(is_int(1))
    print(is_int(1.5))
    print(is_float(1.5))
    print(is_float(1))
    print(is_number(1))
    print(is_number(1.5))
    print(is_number("1"))
    print(is_text("x"))
    print(is_text(1))
    print(is_array([1]))
    print(is_array(1))
    print(is_record(P(1, 2)))
    print(is_record([1]))
    print(is_bytes(bytes_from_str("x")))
    print(is_bytes("x"))
    print(is_complex(conj(1)))
    print(is_complex(1))
    print(json_encode([1, 2, 3]))
    print(json_encode(P(3, 4)))
    print(json_encode(bytes_from_str("hi")))
    print(json_encode(1.5))
    print(json_encode("a\\"b"))
    print(json_encode(to_number("nan")))
    print(is_none(json_decode("null")))
    print(json_decode("true"))
    print(json_decode("false"))
    print(json_decode("123"))
    print(json_decode("-1.5"))
    print(json_decode("\\"hi\\""))
    print(json_decode("[1,2,{\\"a\\":true}]"))
    print(json_decode("{\\"k\\":[1,2]}"))
    print(fnv1a32("hello"))
    print(fnv1a64("hello"))
    print(adler32("Wikipedia"))
    let u = uuid_v4()
    print(strlen(u))
    print(char_at(u, 8))
    print(char_at(u, 13))
    print(char_at(u, 18))
    print(char_at(u, 23))
    return 0
}
print(demo())
'''
    expected = """1
none
null
0
int
float
text
array
record
bytes
complex
1
0
1
0
1
1
0
1
0
1
0
1
0
1
0
1
0
[1,2,3]
[3,4]
{"base64":"aGk="}
1.5
"a\\"b"
null
1
1
0
123
-1.5
hi
[1,2,{"a":true}]
{"k":[1,2]}
1335831723
-6615550055289275125
300286872
36
-
-
-
-
0
"""
    _run(src, tmp_path, expected)


def test_meta_bigint_and_complex(tmp_path):
    src_big = '''#%math = bigint
print(is_bigint(2 ** 100))
print(type_of(2 ** 100))
print(json_encode(2 ** 100))
'''
    _run(src_big, tmp_path, "1\nbigint\n1267650600228229401496703205376\n")
    src_cplx = '''#%math = complex
print(is_complex(complex(1, 2)))
print(type_of(complex(1, 2)))
print(is_number(complex(1, 2)))
print(json_encode(complex(1, 2)))
'''
    _run(src_cplx, tmp_path, "1\ncomplex\n0\n{\"re\":1,\"im\":2}\n")


def test_meta_json_escapes_and_errors(tmp_path):
    _run('print(json_encode(text_concat("a", chr(10))))\n'
         'print(json_decode("\\"\\\\u4f60\\\\u597d\\""))\n',
         tmp_path, '"a\\n"\n你好\n')
    cases = [
        ('print(json_decode(""))\n', "invalid JSON"),
        ('print(json_decode("{"))\n', "invalid JSON"),
        ('print(json_decode("[1,]"))\n', "invalid JSON"),
        ('print(json_decode("01"))\n', "invalid JSON"),
        ('print(json_decode("true false"))\n', "trailing characters"),
        ('print(json_decode("\\"a"))\n', "invalid JSON"),
        ('print(fnv1a32(123))\n', "fnv1a32 expects bytes or text arguments"),
    ]
    for src, needle in cases:
        _err(src, tmp_path, needle)


# --------------------------------------------------------------------------
# Crypto extra (12)
# --------------------------------------------------------------------------
def _hkdf_sha512(ikm: bytes, salt: bytes, info: bytes, length: int) -> bytes:
    prk = hmac.new(salt if salt else b"\x00" * 64, ikm, hashlib.sha512).digest()
    t = b""
    okm = b""
    i = 1
    while len(okm) < length:
        t = hmac.new(prk, t + info + bytes([i]), hashlib.sha512).digest()
        okm += t
        i += 1
    return okm[:length]


def test_crypto_apis(tmp_path):
    sha3_abc = hashlib.sha3_512(b"abc").hexdigest()
    sha3_empty = hashlib.sha3_512(b"").hexdigest()
    shake128_16 = hashlib.shake_128(b"abc").hexdigest(16)
    shake256_32 = hashlib.shake_256(b"abc").hexdigest(32)
    hmac_hex = hmac.new(b"key", b"msg", hashlib.sha512).hexdigest()
    hkdf_hex = _hkdf_sha512(b"ikm", b"salt", b"info", 32).hex()
    pbkdf2_hex = hashlib.pbkdf2_hmac("sha512", b"password", b"salt", 2, 16).hex()
    a85_man = base64.a85encode(b"Man is distinguished", adobe=True)[2:-2].decode()
    a85_abcd = base64.a85encode(b"abcd", adobe=True)[2:-2].decode()
    src = f'''print(hex_encode(sha3_512("abc")))
print(sha3_512_hex("abc"))
print(hex_encode(sha3_512("")))
print(hex_encode(shake128("abc", 16)))
print(bytes_len(shake128("abc", 0)))
print(hex_encode(shake256("abc", 32)))
print(hex_encode(hmac_sha512("key", "msg")))
print(hmac_sha512_hex("key", "msg"))
print(hex_encode(hkdf_sha512("ikm", "salt", "info", 32)))
print(hex_encode(pbkdf2_sha512("password", "salt", 2, 16)))
print(strlen(random_hex(8)))
print(strlen(random_hex(0)))
print(type_of(random_u64()))
print(base85_encode("Man is distinguished"))
print(base85_encode("abcd"))
print(base85_encode(bytes_alloc(4)))
print(bytes_len(base85_decode("z")))
print(hex_encode(base85_decode(" <~z z ~> ")))
print(str_from_bytes(base85_decode(base85_encode("hello"))))
print(str_from_bytes(base85_decode("<~{a85_man}~>")))
print(str_from_bytes(base85_decode("{a85_man}")))
'''
    expected = "\n".join([
        sha3_abc,
        sha3_abc,
        sha3_empty,
        shake128_16,
        "0",
        shake256_32,
        hmac_hex,
        hmac_hex,
        hkdf_hex,
        pbkdf2_hex,
        "16",
        "0",
        "int",
        a85_man,
        a85_abcd,
        "z",
        "4",
        "0000000000000000",
        "hello",
        "Man is distinguished",
        "Man is distinguished",
    ]) + "\n"
    _run(src, tmp_path, expected)


def test_crypto_errors(tmp_path):
    cases = [
        ('print(shake128("a", -1))\n', "shake128 output length out of range"),
        ('print(shake256("a", 1048577))\n', "shake256 output length out of range"),
        ('print(hkdf_sha512("i", "s", "n", 16321))\n', "hkdf_sha512 length out of range"),
        ('print(pbkdf2_sha512("p", "s", 0, 16))\n', "pbkdf2_sha512 parameters out of range"),
        ('print(pbkdf2_sha512("p", "s", 10000001, 16))\n', "pbkdf2_sha512 parameters out of range"),
        ('print(pbkdf2_sha512("p", "s", 1, 0))\n', "pbkdf2_sha512 parameters out of range"),
        ('print(pbkdf2_sha512("p", "s", 1, 4097))\n', "pbkdf2_sha512 parameters out of range"),
        ('print(random_hex(-1))\n', "random_hex length out of range"),
        ('print(random_hex(1048577))\n', "random_hex length out of range"),
        ('print(base85_decode("!"))\n', "base85_decode: incomplete final tuple"),
        ('print(base85_decode("uuuuu"))\n', "base85_decode: tuple overflow"),
        ('print(base85_decode("abc~>x"))\n', "base85_decode: trailing characters"),
        ('print(base85_decode("<~z"))\n', "base85_decode: unterminated <~ delimiter"),
        ('print(base85_decode("z!"))\n', "base85_decode: incomplete final tuple"),
    ]
    for src, needle in cases:
        _err(src, tmp_path, needle)


# --------------------------------------------------------------------------
# Registry / arity contract for all 119 APIs
# --------------------------------------------------------------------------
@pytest.mark.parametrize("name", ALL_APIS)
def test_new_api_registered_and_rejects_bad_arity(name, tmp_path):
    call = f"{name}(1)" if name in NO_ARG_APIS else f"{name}()"
    r = run_source(f"print({call})\n", tmp_path=tmp_path, name="arity.cos")
    assert r.returncode != 0, f"{name} accepted bad arity"
    assert name in r.stderr and "expects" in r.stderr, r.stderr
