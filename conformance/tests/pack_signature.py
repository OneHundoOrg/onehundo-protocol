"""
Reference implementation of the OneHundo pack signing input (no third-party dependencies).

    message = b"onehundo:pack:v1\\x00" + JCS(signing_object)
    signing_object = {
        "entries":   {<archive path>: <lowercase hex SHA-256>, ...},  # every file except manifest.json
        "manifest":  <manifest.json with the top-level "signature" member removed>,
        "signature": <the signature object with its "sig" member removed>,
    }

JCS is RFC 8785. Ed25519 is RFC 8032 (pure); verification is strict: S < L, canonical point
encodings, and small-order A or R rejected. This module is for conformance fixtures and tests
only; it is not constant-time and must never hold a production signing key.
"""

import decimal
import hashlib
import json
import zipfile
from pathlib import Path
from typing import Any, Dict, Optional, Tuple

DOMAIN_PREFIX = b"onehundo:pack:v1\x00"

# ---------------------------------------------------------------- RFC 8785 (JCS)


def _jcs_number(value: Any) -> str:
    if isinstance(value, bool):
        raise TypeError("bool is not a number")
    if isinstance(value, int):
        if abs(value) <= 2**53:
            return str(value)
        value = float(value)
    if value != value or value in (float("inf"), float("-inf")):
        raise ValueError("NaN and Infinity are not valid JSON")
    if value == 0:
        return "0"
    sign = "-" if value < 0 else ""
    tup = decimal.Decimal(repr(abs(value))).normalize().as_tuple()
    digits = "".join(str(d) for d in tup.digits)
    k = len(digits)
    n = k + tup.exponent  # decimal point position, as in ECMAScript Number::toString
    if k <= n <= 21:
        out = digits + "0" * (n - k)
    elif 0 < n <= 21:
        out = digits[:n] + "." + digits[n:]
    elif -6 < n <= 0:
        out = "0." + "0" * (-n) + digits
    else:
        e = n - 1
        exp = ("+" if e >= 0 else "-") + str(abs(e))
        out = (digits if k == 1 else digits[0] + "." + digits[1:]) + "e" + exp
    return sign + out


def jcs(value: Any) -> bytes:
    """Serialize a parsed JSON value per RFC 8785."""
    return _jcs(value).encode("utf-8")


def _jcs(value: Any) -> str:
    if value is None:
        return "null"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, (int, float)):
        return _jcs_number(value)
    if isinstance(value, str):
        return json.dumps(value, ensure_ascii=False)
    if isinstance(value, list):
        return "[" + ",".join(_jcs(v) for v in value) + "]"
    if isinstance(value, dict):
        keys = sorted(value.keys(), key=lambda k: k.encode("utf-16-be"))
        return "{" + ",".join(json.dumps(k, ensure_ascii=False) + ":" + _jcs(value[k]) for k in keys) + "}"
    raise TypeError(f"unsupported JSON type {type(value)!r}")


# ---------------------------------------------------------------- RFC 8032 (Ed25519)

_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _P - 2, _P) % _P
_SQRT_M1 = pow(2, (_P - 1) // 4, _P)


def _add(a, b):
    x1, y1, z1, t1 = a
    x2, y2, z2, t2 = b
    A = (y1 - x1) * (y2 - x2) % _P
    B = (y1 + x1) * (y2 + x2) % _P
    C = 2 * t1 * t2 * _D % _P
    D = 2 * z1 * z2 % _P
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % _P, G * H % _P, F * G % _P, E * H % _P)


def _mul(s: int, pt):
    q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            q = _add(q, pt)
        pt = _add(pt, pt)
        s >>= 1
    return q


def _equal(a, b) -> bool:
    return (a[0] * b[2] - b[0] * a[2]) % _P == 0 and (a[1] * b[2] - b[1] * a[2]) % _P == 0


def _recover_x(y: int, sign: int) -> Optional[int]:
    if y >= _P:
        return None
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P != 0:
        x = x * _SQRT_M1 % _P
    if (x * x - x2) % _P != 0:
        return None
    if (x & 1) != sign:
        x = _P - x
    return x


_GY = 4 * pow(5, _P - 2, _P) % _P
_GX = _recover_x(_GY, 0)
_G = (_GX, _GY, 1, _GX * _GY % _P)
_IDENTITY = (0, 1, 1, 0)


def _compress(pt) -> bytes:
    zinv = pow(pt[2], _P - 2, _P)
    x, y = pt[0] * zinv % _P, pt[1] * zinv % _P
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _decompress(b: bytes):
    if len(b) != 32:
        return None
    y = int.from_bytes(b, "little")
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, x * y % _P)


def _h(*parts: bytes) -> int:
    return int.from_bytes(hashlib.sha512(b"".join(parts)).digest(), "little")


def _expand(secret: bytes) -> Tuple[int, bytes]:
    h = hashlib.sha512(secret).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(secret: bytes) -> bytes:
    a, _ = _expand(secret)
    return _compress(_mul(a, _G))


def sign(secret: bytes, msg: bytes) -> bytes:
    a, prefix = _expand(secret)
    A = _compress(_mul(a, _G))
    r = _h(prefix, msg) % _L
    R = _compress(_mul(r, _G))
    k = _h(R, A, msg) % _L
    return R + int.to_bytes((r + k * a) % _L, 32, "little")


def verify_strict(public: bytes, msg: bytes, sig: bytes) -> bool:
    if len(public) != 32 or len(sig) != 64:
        return False
    A = _decompress(public)
    R = _decompress(sig[:32])
    if A is None or R is None:
        return False
    s = int.from_bytes(sig[32:], "little")
    if s >= _L:
        return False
    if _equal(_mul(8, A), _IDENTITY) or _equal(_mul(8, R), _IDENTITY):
        return False
    k = _h(sig[:32], public, msg) % _L
    # Cofactorless check, as in ed25519-dalek verify_strict: [S]B - [k]A must encode to R.
    neg_a = ((_P - A[0]) % _P, A[1], A[2], (_P - A[3]) % _P)
    return _compress(_add(_mul(s, _G), _mul(k, neg_a))) == sig[:32]


# ---------------------------------------------------------------- pack signing input


def archive_entries(path: Path) -> Dict[str, bytes]:
    with zipfile.ZipFile(path) as zf:
        return {i.filename: zf.read(i) for i in zf.infolist() if not i.filename.endswith("/")}


def signing_message(manifest: Dict[str, Any], entries: Dict[str, bytes]) -> bytes:
    signature = manifest.get("signature")
    if not isinstance(signature, dict):
        raise ValueError("manifest has no signature object")
    body = {k: v for k, v in manifest.items() if k != "signature"}
    sig_meta = {k: v for k, v in signature.items() if k != "sig"}
    digests = {
        name: hashlib.sha256(data).hexdigest() for name, data in entries.items() if name != "manifest.json"
    }
    return DOMAIN_PREFIX + jcs({"entries": digests, "manifest": body, "signature": sig_meta})


def verify_pack(path: Path) -> Tuple[bool, str]:
    """Return (signature_valid, detail) for a .onehundo archive."""
    entries = archive_entries(path)
    manifest = json.loads(entries["manifest.json"].decode("utf-8"))
    sig = manifest.get("signature")
    if sig is None:
        return False, "unsigned"
    if sig.get("alg") != "ed25519" or sig.get("canonicalization") != "rfc8785-jcs":
        return False, "unsupported alg or canonicalization"
    try:
        public = bytes.fromhex(sig["signer_public_key"])
        raw_sig = bytes.fromhex(sig["sig"])
    except (KeyError, ValueError):
        return False, "malformed key or signature encoding"
    if verify_strict(public, signing_message(manifest, entries), raw_sig):
        return True, "valid"
    return False, "signature does not verify"


def self_test() -> None:
    """RFC 8032 section 7.1 TEST 1 and TEST 2, plus RFC 8785 number examples."""
    sk = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
    pk = bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
    sig = bytes.fromhex(
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
    )
    assert public_key(sk) == pk
    assert sign(sk, b"") == sig
    assert verify_strict(pk, b"", sig)
    assert not verify_strict(pk, b"x", sig)
    sk2 = bytes.fromhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")
    sig2 = bytes.fromhex(
        "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
    )
    assert sign(sk2, b"\x72") == sig2
    # S + L must be rejected (malleability).
    s_plus_l = int.from_bytes(sig[32:], "little") + _L
    assert not verify_strict(pk, b"", sig[:32] + int.to_bytes(s_plus_l, 32, "little"))
    for num, want in [
        (0, "0"), (-0.0, "0"), (1e21, "1e+21"), (1e-7, "1e-7"), (123e-20, "1.23e-18"),
        (333333333.3333333, "333333333.3333333"), (9007199254740992, "9007199254740992"),
        (4.5, "4.5"), (2e-3, "0.002"), (0.000001, "0.000001"), (1e20, "100000000000000000000"),
    ]:
        assert _jcs_number(num) == want, (num, _jcs_number(num), want)
    assert jcs({"b": [1, "€", None], "a": {"é": True, "\U0001f600": 1, "דּ": 2}}) == (
        '{"a":{"é":true,"\U0001f600":1,"דּ":2},"b":[1,"€",null]}'.encode("utf-8")
    )
