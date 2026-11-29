#!/usr/bin/env python3
"""
Regenerates conformance/fixtures/packs/signed/ (signed pack fixtures, keyring, expected outcomes).

The signing key is the published RFC 8032 section 7.1 TEST 1 key. It is public knowledge and exists
only so fixtures are reproducible; no client may ship it in a default keyring.

    python3 conformance/tests/make_signed_fixtures.py
"""

import copy
import json
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_signature  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "conformance" / "fixtures" / "packs" / "signed"

TEST_SECRET = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
KEY_ID = "onehundo-conformance-rfc8032-test1"

MANIFEST = {
    "manifest_version": "0.1.0",
    "pack_id": "conformance.signed.sample",
    "pack_version": "1.0.0",
    "canonical_game_id": "conformance.signed",
    "title": "Signed Conformance Sample",
    "authors": ["OneHundo conformance"],
    "matchers": [{"matcher_type": "save_path_glob", "value": "**/conformance-signed/save*.json", "os": "linux"}],
    "profiles": {
        "observation": {
            "enabled": True,
            "sources": [{"source_type": "save_file", "evidence_class": "LOCALLY_OBSERVED", "file_glob": "**/conformance-signed/save*.json"}],
            "rules_file": "rules/save.json",
        }
    },
    "achievements": [
        {
            "canonical_achievement_id": "first_flag",
            "title": "First Flag",
            "description": "Set the first flag in the synthetic save.",
            "points": 10,
            "supported_modes": ["STANDARD", "ENCORE"],
            "minimum_trust_tier": "LOCAL",
        }
    ],
}

SAVE_RULES = {
    "schema_version": "0.1.0",
    "canonical_game_id": "conformance.signed",
    "watchers": [
        {
            "id": "main_json",
            "source_type": "save_file",
            "format": "json",
            "file_glob": "**/conformance-signed/save*.json",
            "max_file_size_bytes": 65536,
            "achievement_rules": [
                {
                    "achievement_id": "first_flag",
                    "conditions": [{"path": "flags.first", "value_type": "bool", "op": "==", "value": True}],
                }
            ],
        }
    ],
}


def write_pack(path: Path, manifest: dict, rules: dict) -> None:
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as zf:
        for name, obj in (("manifest.json", manifest), ("rules/save.json", rules)):
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o644 << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(info, json.dumps(obj, indent=2, ensure_ascii=False) + "\n")


def signed_manifest() -> dict:
    manifest = copy.deepcopy(MANIFEST)
    manifest["signature"] = {
        "alg": "ed25519",
        "key_id": KEY_ID,
        "signer_public_key": pack_signature.public_key(TEST_SECRET).hex(),
        "canonicalization": "rfc8785-jcs",
        "signed_at": "2026-11-29T00:00:00Z",
    }
    rules_bytes = (json.dumps(SAVE_RULES, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    message = pack_signature.signing_message(manifest, {"rules/save.json": rules_bytes})
    manifest["signature"]["sig"] = pack_signature.sign(TEST_SECRET, message).hex()
    return manifest


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    good = signed_manifest()

    write_pack(OUT / "valid_signature.onehundo", good, SAVE_RULES)

    tampered = copy.deepcopy(good)
    tampered["achievements"][0]["points"] = 100
    write_pack(OUT / "tampered_manifest.onehundo", tampered, SAVE_RULES)

    tampered_rules = copy.deepcopy(SAVE_RULES)
    tampered_rules["watchers"][0]["achievement_rules"][0]["conditions"][0]["value"] = False
    write_pack(OUT / "tampered_entry.onehundo", good, tampered_rules)

    bad_sig = copy.deepcopy(good)
    raw = bytearray(bytes.fromhex(bad_sig["signature"]["sig"]))
    raw[5] ^= 0x01
    bad_sig["signature"]["sig"] = raw.hex()
    write_pack(OUT / "bad_signature.onehundo", bad_sig, SAVE_RULES)

    malformed = copy.deepcopy(good)
    malformed["signature"]["sig"] = malformed["signature"]["sig"][:-2]
    write_pack(OUT / "malformed_signature.onehundo", malformed, SAVE_RULES)

    keyring = {
        "keyring_version": "0.1.0",
        "keys": [
            {
                "key_id": KEY_ID,
                "public_key": good["signature"]["signer_public_key"],
                "publisher": "OneHundo conformance",
                "note": "RFC 8032 section 7.1 TEST 1 public key. Its secret is published; test use only, never trust in production.",
            }
        ],
    }
    (OUT / "trusted-keys.json").write_text(json.dumps(keyring, indent=2) + "\n", encoding="utf-8")

    expected = {
        "keyring": "trusted-keys.json",
        "fixtures": {
            "valid_signature.onehundo": {"structure": "valid", "signature": "valid", "with_keyring": "VERIFIED_TRUSTED_KEY", "without_keyring": "VERIFIED_UNKNOWN_KEY"},
            "tampered_manifest.onehundo": {"structure": "valid", "signature": "invalid", "with_keyring": "INVALID_SIGNATURE", "without_keyring": "INVALID_SIGNATURE"},
            "tampered_entry.onehundo": {"structure": "valid", "signature": "invalid", "with_keyring": "INVALID_SIGNATURE", "without_keyring": "INVALID_SIGNATURE"},
            "bad_signature.onehundo": {"structure": "valid", "signature": "invalid", "with_keyring": "INVALID_SIGNATURE", "without_keyring": "INVALID_SIGNATURE"},
            "malformed_signature.onehundo": {"structure": "invalid", "signature": "invalid", "with_keyring": "INVALID_SIGNATURE", "without_keyring": "INVALID_SIGNATURE"},
        },
    }
    (OUT / "expected.json").write_text(json.dumps(expected, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {OUT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
