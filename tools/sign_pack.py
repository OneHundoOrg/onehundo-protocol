#!/usr/bin/env python3
"""Sign, verify, and emit platform registration metadata for .onehundo ZIP archives.

Production signing is performed by OpenSSL from a caller-supplied private-key path. The key is
never copied into the archive or emitted. The registration JSON is safe to review and contains
the manifest, archive SHA-256, and exact entry digest map needed by the platform verifier.
"""

import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
import zipfile
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from conformance.tests.pack_signature import DOMAIN_PREFIX, jcs, verify_strict


def entries(archive: zipfile.ZipFile) -> dict[str, str]:
    out = {}
    seen = set()
    for item in archive.infolist():
        if item.is_dir():
            continue
        parts = item.filename.replace("\\", "/").split("/")
        if item.filename in seen or item.filename.startswith(("/", "\\")) or any(part in ("", ".", "..") for part in parts):
            raise ValueError(f"unsafe or duplicate archive path: {item.filename}")
        seen.add(item.filename)
        if item.filename != "manifest.json":
            out[item.filename] = hashlib.sha256(archive.read(item)).hexdigest()
    if "manifest.json" not in archive.namelist():
        raise ValueError("archive has no manifest.json")
    return dict(sorted(out.items()))


def signing_message(manifest: dict, digests: dict[str, str]) -> bytes:
    body = {k: v for k, v in manifest.items() if k != "signature"}
    sig_meta = {k: v for k, v in manifest["signature"].items() if k != "sig"}
    return DOMAIN_PREFIX + jcs({"entries": digests, "manifest": body, "signature": sig_meta})


def public_raw(private_key: Path) -> bytes:
    der = subprocess.check_output(["openssl", "pkey", "-in", str(private_key), "-pubout", "-outform", "DER"])
    if len(der) != 44 or der[:12] != bytes.fromhex("302a300506032b6570032100"):
        raise ValueError("private key must be an Ed25519 PEM key")
    return der[-32:]


def archive_record(path: Path) -> dict:
    with zipfile.ZipFile(path) as zf:
        digests = entries(zf)
        manifest = json.loads(zf.read("manifest.json"))
    return {"manifest": manifest, "entry_digests": digests,
            "pack_sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def rewrite(path: Path, manifest: dict) -> None:
    with zipfile.ZipFile(path) as src:
        files = [(i, src.read(i)) for i in src.infolist() if not i.is_dir()]
    tmp = path.with_suffix(path.suffix + ".tmp")
    with zipfile.ZipFile(tmp, "w") as dst:
        for info, data in files:
            if info.filename == "manifest.json":
                data = (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode()
            dst.writestr(info, data)
    tmp.replace(path)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    sign = sub.add_parser("sign", help="sign an archive in place")
    sign.add_argument("archive", type=Path)
    sign.add_argument("--private-key", required=True, type=Path)
    sign.add_argument("--key-id", required=True)
    sign.add_argument("--signed-at", default=None, help="RFC3339 UTC; defaults to current UTC")
    verify = sub.add_parser("verify", help="verify the embedded signature and print registration JSON")
    verify.add_argument("archive", type=Path)
    args = parser.parse_args()

    if args.command == "sign":
        record = archive_record(args.archive)
        manifest = record["manifest"]
        raw_key = public_raw(args.private_key)
        manifest["signature"] = {"alg": "ed25519", "key_id": args.key_id,
            "signer_public_key": raw_key.hex(), "canonicalization": "rfc8785-jcs",
            "signed_at": args.signed_at or datetime.now(timezone.utc).isoformat().replace("+00:00", "Z"), "sig": "00" * 64}
        msg = signing_message(manifest, record["entry_digests"])
        with tempfile.NamedTemporaryFile() as message, tempfile.NamedTemporaryFile() as signature:
            message.write(msg); message.flush()
            subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", str(args.private_key),
                            "-in", message.name, "-out", signature.name], check=True)
            manifest["signature"]["sig"] = Path(signature.name).read_bytes().hex()
        rewrite(args.archive, manifest)
        print(json.dumps(archive_record(args.archive), indent=2))
        return

    record = archive_record(args.archive)
    manifest = record["manifest"]
    sig = manifest.get("signature")
    if not isinstance(sig, dict) or len(sig.get("signer_public_key", "")) != 64:
        raise ValueError("manifest has no valid signature block")
    message = signing_message(manifest, record["entry_digests"])
    public_bytes = bytes.fromhex(sig["signer_public_key"])
    signature_bytes = bytes.fromhex(sig["sig"])
    if not verify_strict(public_bytes, message, signature_bytes):
        raise ValueError("strict Ed25519 verification failed")
    key_der = bytes.fromhex("302a300506032b6570032100") + bytes.fromhex(sig["signer_public_key"])
    with tempfile.TemporaryDirectory() as td:
        td = Path(td); (td / "pub.der").write_bytes(key_der)
        subprocess.run(["openssl", "pkey", "-pubin", "-inform", "DER", "-in", str(td / "pub.der"), "-out", str(td / "pub.pem")], check=True)
        (td / "message").write_bytes(message)
        (td / "sig").write_bytes(signature_bytes)
        subprocess.run(["openssl", "pkeyutl", "-verify", "-pubin", "-inkey", str(td / "pub.pem"),
                        "-rawin", "-in", str(td / "message"), "-sigfile", str(td / "sig")], check=True,
                       stdout=subprocess.DEVNULL)
    record["key_fingerprint"] = hashlib.sha256(bytes.fromhex(sig["signer_public_key"])).hexdigest()
    print(json.dumps(record, indent=2))


if __name__ == "__main__":
    main()
