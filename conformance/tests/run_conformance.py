#!/usr/bin/env python3
"""
End-to-end conformance runner for onehundo-protocol:
1. Validates all JSON Schema Draft 2020-12 files and OpenAPI 3.1 spec.
2. Verifies all internal markdown links resolve cleanly.
3. Exercises onehundo-validate against all positive fixtures and generated
   negative security/malformed cases (zip-slip, symlinks, zip-bombs, bad schemas).
4. Verifies the Ed25519 signed-pack fixtures (RFC 8785 JCS signing input) against
   conformance/fixtures/packs/signed/expected.json with the pure-Python reference.
5. Checks TRUSTED vs. SELF_REPORTED cases (daemon and platform rules) and sync envelopes that
   carry trust_classification and provenance against the OpenAPI contract.
6. Checks onehundo.sidecar.json fixtures: the schema and onehundo-validate must agree on each one,
   and files over 64 KiB are rejected.
"""

import json
import os
import re
import subprocess
import sys
import tempfile
import warnings
import zipfile
from pathlib import Path
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_signature  # noqa: E402
import trust_classification  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
VALIDATOR_BIN = ROOT / "tools" / "onehundo-validate" / "target" / "debug" / "onehundo-validate"


def check_json_schemas() -> None:
    schema_files = sorted((ROOT / "schemas").rglob("*.schema.json"))
    assert len(schema_files) >= 7, "Expected at least 7 schema files"
    for sf in schema_files:
        data = json.loads(sf.read_text(encoding="utf-8"))
        assert data.get("$schema") == "https://json-schema.org/draft/2020-12/schema", (
            f"{sf}: must declare Draft 2020-12 $schema"
        )
        assert "$id" in data and data["$id"].startswith("https://schemas.onehundo.org/"), (
            f"{sf}: missing canonical $id"
        )
        # Verify internal #/$defs/... refs exist
        defs = data.get("$defs", {})
        raw = json.dumps(data)
        for ref in re.findall(r'"#\/\$defs\/([^"]+)"', raw):
            assert ref in defs, f"{sf}: broken internal $ref #/$defs/{ref}"
    print(f"[OK] Verified {len(schema_files)} JSON Schema Draft 2020-12 files")


def check_openapi_spec() -> None:
    spec_path = ROOT / "schemas" / "sync" / "openapi.yaml"
    spec = yaml.safe_load(spec_path.read_text(encoding="utf-8"))
    assert spec.get("openapi") == "3.1.0", "OpenAPI version must be 3.1.0"
    paths = spec.get("paths", {})
    for required_path in [
        "/v1/devices/register",
        "/v1/packs/resolve",
        "/v1/packs/index",
        "/v1/sync/events",
        "/v1/progression/{canonical_game_id}",
    ]:
        assert required_path in paths, f"Missing OpenAPI endpoint {required_path}"

    schemas = spec.get("components", {}).get("schemas", {})
    for req_schema in [
        "ProgressionMode",
        "TrustTier",
        "EvidenceClass",
        "VerificationState",
        "ReceiptStatus",
        "AcceptanceStatus",
    ]:
        assert req_schema in schemas, f"Missing OpenAPI component schema {req_schema}"

    assert schemas["ReceiptStatus"]["enum"] == ["RECEIVED", "DUPLICATE"]
    assert schemas["AcceptanceStatus"]["enum"] == ["ACCEPTED", "PENDING_REVIEW", "REJECTED"]

    resolve_params = {p["name"]: p for p in paths["/v1/packs/resolve"]["get"]["parameters"]}
    matcher_enum = set(resolve_params["matcher_type"]["schema"]["enum"])
    for req_matcher in ["rom_hash", "recomp_game_id", "build_id", "platform_id", "sidecar_uuid", "asset_archive_hash", "executable", "app_id", "save_path_glob"]:
        assert req_matcher in matcher_enum, f"OpenAPI resolvePack missing matcher_type {req_matcher}"

    # Check component refs resolve
    raw = json.dumps(spec)
    for ref in re.findall(r'"#\/components\/schemas\/([^"]+)"', raw):
        assert ref in schemas, f"Broken OpenAPI $ref #/components/schemas/{ref}"
    print("[OK] Verified OpenAPI 3.1.0 specification and Receipt vs. Acceptance separation")

    # Contract bounds match the platform's enforcement, and abuse responses are documented.
    env = schemas["SyncEventEnvelope"]["properties"]
    for field, limit in [("canonical_game_id", 128), ("producer_id", 128), ("key", 128), ("string_value", 512), ("idempotency_key", 320)]:
        assert env[field].get("maxLength") == limit, f"SyncEventEnvelope.{field} maxLength must be {limit}"
    result = schemas["SyncEventResult"]["properties"]
    assert result["idempotency_key"].get("maxLength") == env["idempotency_key"]["maxLength"], "response idempotency_key echoes the request's bounds"
    assert schemas["ErrorResponse"]["properties"]["message"].get("maxLength") == 512
    assert schemas["ErrorResponse"]["properties"]["code"].get("maxLength") == 64
    responses = spec.get("components", {}).get("responses", {})
    assert "Retry-After" in responses["TooManyRequests"]["headers"], "429 must document Retry-After"
    for path, codes in [("/v1/sync/events", ("413", "429")), ("/v1/devices/register", ("413", "429"))]:
        got = paths[path]["post"]["responses"]
        for code in codes:
            assert code in got, f"{path} must document {code}"
    for ref in re.findall(r'"#\/components\/responses\/([^"]+)"', raw):
        assert ref in responses, f"Broken OpenAPI $ref #/components/responses/{ref}"
    print("[OK] Verified OpenAPI size bounds and 413 / 429 (Retry-After) responses")


def check_schema_bounds() -> None:
    """Exercises the manifest, save-rules, and observation schemas' own patterns and bounds (no jsonschema dependency)."""
    manifest = json.loads((ROOT / "schemas" / "pack" / "manifest.schema.json").read_text(encoding="utf-8"))
    defs, props = manifest["$defs"], manifest["properties"]
    ach = defs["achievement_definition"]["properties"]
    icon = re.compile(ach["icon_path"]["pattern"])
    module = re.compile(defs["wasm_sandbox_metadata"]["properties"]["module_path"]["pattern"])
    for ok in ["assets/icon.png", "assets/a/b-c_d.v2.webp"]:
        assert icon.search(ok), f"icon_path should accept {ok}"
    for bad in ["assets/../x.png", "assets/./x.png", "assets//x.png", "assets/a/../../x.png", "assets/.x.png"]:
        assert not icon.search(bad), f"icon_path must reject {bad}"
    assert module.search("rules/eval/main.wasm") and not module.search("rules/../main.wasm")
    rules = defs["semantic_profile"]["properties"]["rules_file"]
    rules_ok, rules_not = re.compile(rules["pattern"]), re.compile(rules["not"]["pattern"])
    for ok in ["achievements/default.json", "rules/memory.json", "rules/save.json"]:
        assert rules_ok.search(ok) and not rules_not.search(ok), f"rules_file should accept {ok}"
    for bad in ["../x.json", "a/../x.json", "./x.json", "/etc/x.json"]:
        assert not rules_ok.search(bad) or rules_not.search(bad), f"rules_file must reject {bad}"
    obs_rules = defs["observation_profile"]["properties"]["rules_file"]
    obs_ok, obs_not = re.compile(obs_rules["pattern"]), re.compile(obs_rules["not"]["pattern"])
    assert obs_ok.search("rules/save.json") and not obs_not.search("rules/save.json")
    assert obs_not.search("rules/../save.json")
    glob_not = re.compile(defs["observation_profile"]["properties"]["sources"]["items"]["properties"]["file_glob"]["not"]["pattern"])
    assert not glob_not.search("**/progress.sav")
    for bad in ["../*.sav", "/home/*/x", "C:/Saves/*", "a\\b", "x/../y"]:
        assert glob_not.search(bad), f"file_glob must reject {bad}"
    wp_not = re.compile(defs["observation_profile"]["properties"]["watch_paths"]["items"]["properties"]["path_glob"]["not"]["pattern"])
    assert not wp_not.search("$HOME/.local/share/shadPS4/*")
    assert wp_not.search("$HOME/../etc/passwd")
    bounds = {
        "authors": props["authors"], "matchers": props["matchers"], "achievements": props["achievements"],
        "regions": defs["memory_profile"]["properties"]["regions"],
        "producer_ids": defs["semantic_profile"]["properties"]["producer_ids"],
        "declared_stats": defs["semantic_profile"]["properties"]["declared_stats"],
        "sources": defs["observation_profile"]["properties"]["sources"],
        "watch_paths": defs["observation_profile"]["properties"]["watch_paths"],
        "supported_modes": ach["supported_modes"],
    }
    for name, node in bounds.items():
        assert isinstance(node.get("maxItems"), int), f"manifest {name} must declare maxItems"

    save_schema = json.loads((ROOT / "schemas" / "pack" / "save-rules.schema.json").read_text(encoding="utf-8"))
    save_defs = save_schema["$defs"]
    assert isinstance(save_schema["properties"]["watchers"].get("maxItems"), int)
    assert isinstance(save_defs["save_watcher"]["properties"]["achievement_rules"].get("maxItems"), int)
    assert isinstance(save_defs["save_watcher"]["properties"]["stat_rules"].get("maxItems"), int)

    obs = json.loads((ROOT / "schemas" / "external-observation" / "observation-record.schema.json").read_text(encoding="utf-8"))
    assert obs["properties"]["trust_tier"]["enum"] == ["LOCAL"], "Plane C records must be LOCAL only"
    cond = obs["allOf"][0]
    restricted = set(cond["if"]["properties"]["evidence_class"]["enum"])
    for rec in json.loads((ROOT / "conformance" / "fixtures" / "observation" / "steam_local_save.oh-obs.json").read_text(encoding="utf-8")):
        assert rec["trust_tier"] in obs["properties"]["trust_tier"]["enum"], "fixture trust_tier must satisfy the schema"
        if rec["evidence_class"] in restricted:
            assert rec["verification_state"] != "VERIFIED", "fixture must satisfy the VERIFIED conditional"
    print("[OK] Verified manifest, save-rules patterns, maxItems bounds and Plane C LOCAL-only trust tier")


def check_markdown_links() -> None:
    md_files = [
        p for p in ROOT.rglob("*.md")
        if ".git" not in p.parts and "target" not in p.parts and "skills" not in p.parts
    ]
    link_re = re.compile(r"\[[^\]]+\]\(([^)#]+)(?:#[^)]+)?\)")
    for mf in md_files:
        text = mf.read_text(encoding="utf-8")
        # Ignore fenced code blocks
        cleaned = re.sub(r"```.*?```", "", text, flags=re.DOTALL)
        for target in link_re.findall(cleaned):
            if target.startswith(("http://", "https://", "mailto:")):
                continue
            resolved = (mf.parent / target).resolve()
            # Pointers to the workspace guidance (`../AGENTS.md`) leave the repo and
            # can't be checked from a standalone checkout such as CI.
            if not resolved.is_relative_to(ROOT):
                continue
            assert resolved.exists(), f"{mf}: broken markdown link -> {target}"
    print(f"[OK] Verified markdown links across {len(md_files)} files")


def run_validator(mode: str, path: Path, expect_ok: bool) -> None:
    res = subprocess.run(
        [str(VALIDATOR_BIN), mode, str(path)],
        capture_output=True,
        text=True,
        check=False,
    )
    if expect_ok and res.returncode != 0:
        raise AssertionError(
            f"Expected validator OK on {path}, got exit {res.returncode}:\n{res.stderr}"
        )
    if not expect_ok and res.returncode == 0:
        raise AssertionError(
            f"Expected validator REJECT on {path}, but it succeeded:\n{res.stdout}"
        )


def check_fixtures_and_security() -> None:
    # Always (re)build: a stale binary would validate fixtures against an old contract.
    subprocess.run(
        ["cargo", "build", "--quiet", "--manifest-path", str(ROOT / "tools" / "onehundo-validate" / "Cargo.toml")],
        check=True,
    )

    positive = [
        ROOT / "conformance" / "fixtures" / "packs" / "bbport_sample.onehundo",
        ROOT / "conformance" / "fixtures" / "sparse" / "shared_game_emulated.oh-sparse.jsonl",
        ROOT / "conformance" / "fixtures" / "full-snapshot" / "shared_game_recomp.oh-snap.zst",
        ROOT / "conformance" / "fixtures" / "semantic" / "bbport_sample.oh-events.jsonl",
        ROOT / "conformance" / "fixtures" / "observation" / "steam_local_save.oh-obs.json",
    ]
    for p in positive:
        run_validator("auto", p, expect_ok=True)
    print(f"[OK] Verified {len(positive)} positive conformance fixtures")

    valid_manifest = {
        "manifest_version": "0.1.0",
        "pack_id": "test.negative.pack",
        "canonical_game_id": "test.game",
        "title": "Negative Security Test Pack",
        "matchers": [{"matcher_type": "build_id", "value": "test-1"}],
        "profiles": {"semantic": {"enabled": True, "producer_ids": ["test_prod"]}},
        "achievements": [{
            "canonical_achievement_id": "ach_one",
            "title": "One",
            "description": "Test",
            "points": 10,
            "supported_modes": ["STANDARD"],
            "minimum_trust_tier": "LOCAL",
        }],
    }

    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)

        # Positive: Stage 1 multi-matcher + declarative save rules pack
        stage1_manifest = {
            "manifest_version": "0.1.0",
            "pack_id": "test.stage1.declarative",
            "canonical_game_id": "test.stage1",
            "title": "Stage 1 Declarative Test",
            "matchers": [
                {"matcher_type": "executable", "value": "game.exe", "os": "windows", "launcher": "playnite"},
                {"matcher_type": "app_id", "value": "12345", "os": "steamos", "launcher": "steam"},
                {"matcher_type": "save_path_glob", "value": "**/save*.json", "os": "linux"},
            ],
            "profiles": {
                "observation": {
                    "enabled": True,
                    "sources": [{"source_type": "save_file", "evidence_class": "LOCALLY_OBSERVED", "file_glob": "**/save*.json"}],
                    "rules_file": "rules/save.json",
                    "watch_paths": [{"os": "linux", "launcher": "recomp", "path_glob": "$HOME/.local/share/testgame/*"}],
                }
            },
            "achievements": [{
                "canonical_achievement_id": "ach_first",
                "title": "First Flag",
                "description": "Unlock via save rule.",
                "points": 10,
                "supported_modes": ["STANDARD"],
                "minimum_trust_tier": "LOCAL",
            }],
        }
        stage1_rules = {
            "schema_version": "0.1.0",
            "canonical_game_id": "test.stage1",
            "watchers": [{
                "id": "main_json",
                "source_type": "save_file",
                "format": "json",
                "file_glob": "**/save*.json",
                "max_file_size_bytes": 1048576,
                "achievement_rules": [{
                    "achievement_id": "ach_first",
                    "conditions": [{"path": "progress.cleared", "value_type": "bool", "op": "==", "value": True}],
                }],
            }],
        }
        p_stage1 = tmp / "stage1_positive.onehundo"
        with zipfile.ZipFile(p_stage1, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(stage1_manifest))
            zf.writestr("rules/save.json", json.dumps(stage1_rules))
        run_validator("pack", p_stage1, expect_ok=True)

        # Negative Stage 1: declarative save rules with traversal file_glob
        bad_rules = {
            "schema_version": "0.1.0",
            "canonical_game_id": "test.stage1",
            "watchers": [{
                "id": "bad_glob",
                "source_type": "save_file",
                "format": "json",
                "file_glob": "../secret.json",
                "achievement_rules": [{
                    "achievement_id": "ach_first",
                    "conditions": [{"path": "x", "value_type": "bool", "op": "==", "value": True}],
                }],
            }],
        }
        p_bad_rules = tmp / "bad_save_rules.onehundo"
        with zipfile.ZipFile(p_bad_rules, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(stage1_manifest))
            zf.writestr("rules/save.json", json.dumps(bad_rules))
        run_validator("pack", p_bad_rules, expect_ok=False)

        # 1. Zip-slip traversal
        p_slip = tmp / "zip_slip.onehundo"
        with zipfile.ZipFile(p_slip, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(valid_manifest))
            zf.writestr("../../etc/cron.d/pwn.json", "{}")
        run_validator("pack", p_slip, expect_ok=False)

        # 2. Symlink entry
        p_sym = tmp / "symlink.onehundo"
        with zipfile.ZipFile(p_sym, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(valid_manifest))
            zi = zipfile.ZipInfo("assets/evil.json")
            zi.create_system = 3
            zi.external_attr = (0o120777 << 16)
            zf.writestr(zi, "/etc/passwd")
        run_validator("pack", p_sym, expect_ok=False)

        # 3. Compression bomb (> 100:1 ratio)
        p_bomb = tmp / "zip_bomb.onehundo"
        with zipfile.ZipFile(p_bomb, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(valid_manifest))
            # 2 MiB of zeros compresses > 1000:1
            zf.writestr("achievements/bomb.json", b" " * (2 * 1024 * 1024))
        run_validator("pack", p_bomb, expect_ok=False)

        # 4. Disallowed executable file
        p_exe = tmp / "exec.onehundo"
        with zipfile.ZipFile(p_exe, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("manifest.json", json.dumps(valid_manifest))
            zf.writestr("run.exe", b"MZ\x90\x00")
        run_validator("pack", p_exe, expect_ok=False)

        # 5. Missing manifest
        p_nomanifest = tmp / "no_manifest.onehundo"
        with zipfile.ZipFile(p_nomanifest, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("achievements/default.json", "{}")
        run_validator("pack", p_nomanifest, expect_ok=False)

        # 6. Duplicate entry names (two readers could pick different copies)
        p_dup = tmp / "duplicate_entry.onehundo"
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")  # zipfile warns on duplicate names
            with zipfile.ZipFile(p_dup, "w", zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("manifest.json", json.dumps(valid_manifest))
                zf.writestr("achievements/default.json", "{}")
                zf.writestr("achievements/default.json", "[]")
        run_validator("pack", p_dup, expect_ok=False)

        # 7. Plane C claiming DIRECT_INTEGRATION_EVENT
        p_bad_obs = tmp / "bad.oh-obs.json"
        p_bad_obs.write_text(json.dumps({
            "schema_version": "0.1.0",
            "observation_id": "22222222-2222-4222-8222-222222222229",
            "canonical_game_id": "test.game",
            "observer_id": "bad_obs",
            "source_type": "save_file",
            "observed_at": "2026-11-24T12:00:00Z",
            "record_kind": "ACHIEVEMENT_EVIDENCE",
            "key": "ach_one",
            "progression_mode": "STANDARD",
            "trust_tier": "LOCAL",
            "evidence_class": "DIRECT_INTEGRATION_EVENT",
            "verification_state": "UNVERIFIED",
        }), encoding="utf-8")
        run_validator("observation", p_bad_obs, expect_ok=False)

    print("[OK] Verified 8 negative security & malformed conformance cases rejected")


def check_pack_signatures() -> None:
    """Signed-pack fixtures: schema shape, validator structure checks, and Ed25519 over JCS."""
    pack_signature.self_test()
    manifest = json.loads((ROOT / "schemas" / "pack" / "manifest.schema.json").read_text(encoding="utf-8"))
    block = manifest["$defs"]["signature_block"]
    assert block["required"] == ["alg", "key_id", "signer_public_key", "canonicalization", "signed_at", "sig"]
    assert block["additionalProperties"] is False
    assert block["properties"]["alg"]["const"] == "ed25519"
    assert block["properties"]["canonicalization"]["const"] == "rfc8785-jcs"
    sig_props = block["properties"]
    keyring_schema = json.loads((ROOT / "schemas" / "pack" / "trusted-keys.schema.json").read_text(encoding="utf-8"))
    key_props = keyring_schema["$defs"]["trusted_key"]["properties"]

    signed_dir = ROOT / "conformance" / "fixtures" / "packs" / "signed"
    expected = json.loads((signed_dir / "expected.json").read_text(encoding="utf-8"))
    keyring = json.loads((signed_dir / expected["keyring"]).read_text(encoding="utf-8"))
    assert keyring["keyring_version"] == keyring_schema["properties"]["keyring_version"]["const"]
    assert set(keyring) <= set(keyring_schema["properties"])
    trusted = set()
    for key in keyring["keys"]:
        assert set(key) <= set(key_props) and set(keyring_schema["$defs"]["trusted_key"]["required"]) <= set(key)
        assert re.fullmatch(key_props["key_id"]["pattern"].strip("^$"), key["key_id"])
        assert re.fullmatch(key_props["public_key"]["pattern"].strip("^$"), key["public_key"])
        trusted.add((key["key_id"], key["public_key"]))

    for name, want in expected["fixtures"].items():
        path = signed_dir / name
        run_validator("pack", path, expect_ok=want["structure"] == "valid")
        sig = json.loads(pack_signature.archive_entries(path)["manifest.json"])["signature"]
        if want["structure"] == "valid":
            for field in ("key_id", "signer_public_key", "sig"):
                assert re.fullmatch(sig_props[field]["pattern"].strip("^$"), sig[field]), f"{name}: {field}"
        ok, detail = pack_signature.verify_pack(path)
        assert ok == (want["signature"] == "valid"), f"{name}: expected signature {want['signature']}, got {detail}"
        known = ok and (sig["key_id"], sig["signer_public_key"]) in trusted
        with_kr = "VERIFIED_TRUSTED_KEY" if known else ("VERIFIED_UNKNOWN_KEY" if ok else "INVALID_SIGNATURE")
        without_kr = "VERIFIED_UNKNOWN_KEY" if ok else "INVALID_SIGNATURE"
        assert with_kr == want["with_keyring"], f"{name}: with keyring {with_kr} != {want['with_keyring']}"
        assert without_kr == want["without_keyring"], f"{name}: without keyring {without_kr} != {want['without_keyring']}"
    print(f"[OK] Verified {len(expected['fixtures'])} Ed25519 signed-pack fixtures (RFC 8785 JCS, strict verify)")


def check_official_keyring() -> None:
    """The published keyring: schema shape, usable keys, unique ids, and never the test key."""
    schema = json.loads((ROOT / "schemas" / "pack" / "trusted-keys.schema.json").read_text(encoding="utf-8"))
    entry = schema["$defs"]["trusted_key"]
    keyring = json.loads((ROOT / "keyring" / "trusted-keys.json").read_text(encoding="utf-8"))
    assert set(keyring) == set(schema["required"])
    assert keyring["keyring_version"] == schema["properties"]["keyring_version"]["const"]
    test_dir = ROOT / "conformance" / "fixtures" / "packs" / "signed"
    test_keys = {k["public_key"] for k in json.loads((test_dir / "trusted-keys.json").read_text(encoding="utf-8"))["keys"]}
    for key in keyring["keys"]:
        assert set(entry["required"]) <= set(key) <= set(entry["properties"])
        for field in ("key_id", "public_key"):
            assert re.fullmatch(entry["properties"][field]["pattern"].strip("^$"), key[field]), key[field]
        assert len(key.get("note", "")) <= entry["properties"]["note"]["maxLength"]
        assert key["public_key"] not in test_keys, "the published test key is never trusted"
        raw = bytes.fromhex(key["public_key"])
        point = pack_signature._decompress(raw)
        assert point is not None and not pack_signature._equal(pack_signature._mul(8, point), pack_signature._IDENTITY), f"{key['key_id']}: not a usable key"
    for field in ("key_id", "public_key"):
        values = [key[field] for key in keyring["keys"]]
        assert len(values) == len(set(values)), f"duplicate {field}"
    print(f"[OK] Verified the official keyring ({len(keyring['keys'])} key)")


def _openapi_errors(value, schema, components, path="$"):
    """Minimal OpenAPI 3.1 subset checker: $ref, type, enum, const, pattern, maxLength, required, additionalProperties."""
    if "$ref" in schema:
        return _openapi_errors(value, components[schema["$ref"].rsplit("/", 1)[-1]], components, path)
    errors = []
    types = schema.get("type")
    types = [types] if isinstance(types, str) else (types or [])
    py = {"string": str, "integer": int, "number": (int, float), "boolean": bool, "object": dict, "array": list, "null": type(None)}
    if types and not any(isinstance(value, py[t]) and not (t in ("integer", "number") and isinstance(value, bool)) for t in types):
        return [f"{path}: expected {types}"]
    if "enum" in schema and value not in schema["enum"]:
        errors.append(f"{path}: {value!r} not in enum")
    if "const" in schema and value != schema["const"]:
        errors.append(f"{path}: {value!r} != const")
    if isinstance(value, str):
        if "pattern" in schema and not re.search(schema["pattern"], value):
            errors.append(f"{path}: {value!r} fails pattern")
        if "maxLength" in schema and len(value) > schema["maxLength"]:
            errors.append(f"{path}: longer than maxLength")
    if isinstance(value, dict):
        props = schema.get("properties", {})
        for req in schema.get("required", []):
            if req not in value:
                errors.append(f"{path}: missing {req}")
        for k, v in value.items():
            if k in props:
                errors += _openapi_errors(v, props[k], components, f"{path}.{k}")
            elif schema.get("additionalProperties") is False:
                errors.append(f"{path}: unknown property {k}")
    if isinstance(value, list) and "items" in schema:
        for i, v in enumerate(value):
            errors += _openapi_errors(v, schema["items"], components, f"{path}[{i}]")
    return errors


def check_trust_classification() -> None:
    """TRUSTED vs. SELF_REPORTED (instructions/server-and-ecosystem.md section 4)."""
    dims = json.loads((ROOT / "schemas" / "common" / "dimensions.schema.json").read_text(encoding="utf-8"))["$defs"]
    assert dims["trust_classification"]["enum"] == ["TRUSTED", "SELF_REPORTED"]
    assert dims["source_kind"]["enum"] == ["LIVE_RUNTIME", "FILE_IMPORT", "MANUAL"]
    obs = json.loads((ROOT / "schemas" / "external-observation" / "observation-record.schema.json").read_text(encoding="utf-8"))
    assert obs["properties"]["trust_classification"]["const"] == "SELF_REPORTED", "Plane C is always SELF_REPORTED"
    spec = yaml.safe_load((ROOT / "schemas" / "sync" / "openapi.yaml").read_text(encoding="utf-8"))
    components = spec["components"]["schemas"]
    assert components["TrustClassification"]["enum"] == dims["trust_classification"]["enum"]
    assert components["PackVerificationStatus"]["enum"] == dims["pack_verification_status"]["enum"]
    for name in ("SyncEventEnvelope", "SyncEventResult", "AchievementProgressionEntry"):
        assert "trust_classification" in components[name]["properties"], f"{name} lacks trust_classification"
        assert "trust_classification" not in components[name].get("required", []), f"{name}.trust_classification must stay optional"
    for name in ("trust_tier", "evidence_class", "verification_state"):
        assert name in components["SyncEventEnvelope"]["required"], "the four dimensions stay required and separate"
    for name in ("newly_unlocked", "upgraded_to_trusted"):
        assert components["SyncEventResult"]["properties"][name]["type"] == "boolean", f"SyncEventResult.{name} is a boolean"
        assert name not in components["SyncEventResult"]["required"], f"SyncEventResult.{name} must stay optional"
    plane = components["EventProvenance"]["properties"]["ingestion_plane"]
    assert plane["enum"] == ["MEMORY_ARENA", "SEMANTIC_EVENT"], "only live planes (ADR-005)"
    assert set(plane["enum"]) <= set(dims["ingestion_plane"]["enum"])
    assert "ingestion_plane" not in components["EventProvenance"]["required"], "ingestion_plane must stay optional"
    for name in ("earliest_trusted_at", "earliest_self_reported_at"):
        assert name in components["AchievementProgressionEntry"]["properties"], f"AchievementProgressionEntry lacks {name}"
        assert name not in components["AchievementProgressionEntry"]["required"], f"{name} must stay optional"

    cases = json.loads((ROOT / "conformance" / "fixtures" / "trust" / "classification-cases.json").read_text(encoding="utf-8"))["cases"]
    names = set()
    for case in cases:
        assert case["name"] not in names, f"duplicate case {case['name']}"
        names.add(case["name"])
        assert not _openapi_errors(case["provenance"], components["EventProvenance"], components), case["name"]
        got = (trust_classification.daemon_classification(case), trust_classification.platform_classification(case))
        want = (case["expected"]["daemon"], case["expected"]["platform"])
        assert got == want, f"{case['name']}: got {got}, want {want}"
        if got[1] == "TRUSTED":
            assert got[0] == "TRUSTED", f"{case['name']}: the platform never upgrades"
    kinds = {c["expected"]["daemon"] for c in cases} | {c["expected"]["platform"] for c in cases}
    assert kinds == {"TRUSTED", "SELF_REPORTED"}

    envelopes = json.loads((ROOT / "conformance" / "fixtures" / "sync" / "trust-envelopes.json").read_text(encoding="utf-8"))
    errs = _openapi_errors(envelopes["valid_request"], components["SyncEventsRequest"], components)
    assert not errs, f"valid trust envelopes rejected: {errs}"
    for bad in envelopes["invalid_events"]:
        assert _openapi_errors(bad["event"], components["SyncEventEnvelope"], components), f"accepted invalid envelope: {bad['why']}"
    print(f"[OK] Verified {len(cases)} trust classification cases and {len(envelopes['invalid_events']) + 1} sync envelope fixtures")


def check_pack_index() -> None:
    """GET /v1/packs/index (protocol decision 0006): public, one PackResolveResponse per pack."""
    spec = yaml.safe_load((ROOT / "schemas" / "sync" / "openapi.yaml").read_text(encoding="utf-8"))
    op = spec["paths"]["/v1/packs/index"]["get"]
    assert op.get("security") == [], "the pack index is public"
    components = spec["components"]["schemas"]
    cases = json.loads((ROOT / "conformance" / "fixtures" / "sync" / "pack-index.json").read_text(encoding="utf-8"))
    errs = _openapi_errors(cases["valid"], components["PackIndexResponse"], components)
    assert not errs, f"valid pack index rejected: {errs}"
    for bad in cases["invalid"]:
        assert _openapi_errors(bad["value"], components["PackIndexResponse"], components), f"accepted invalid pack index: {bad['name']}"
    print(f"[OK] Verified {len(cases['invalid']) + 1} pack index fixtures")


def check_profile_summary() -> None:
    """GET /v1/profile (protocol ADR-008): authenticated compact desktop profile read."""
    spec = yaml.safe_load((ROOT / "schemas" / "sync" / "openapi.yaml").read_text(encoding="utf-8"))
    op = spec["paths"]["/v1/profile"]["get"]
    assert op.get("security") != [], "profile endpoint must require bearer auth"
    components = spec["components"]["schemas"]
    cases = json.loads((ROOT / "conformance" / "fixtures" / "sync" / "profile.json").read_text(encoding="utf-8"))
    errs = _openapi_errors(cases["valid"], components["ProfileSummaryResponse"], components)
    assert not errs, f"valid profile summary rejected: {errs}"
    for bad in cases["invalid"]:
        assert _openapi_errors(bad["value"], components["ProfileSummaryResponse"], components), f"accepted invalid profile summary: {bad['name']}"
    print(f"[OK] Verified {len(cases['invalid']) + 1} profile summary fixtures")


SIDECAR_MAX_BYTES = 65_536


def _sidecar_schema_errors(doc, schema) -> list:
    """The keywords sidecar.schema.json uses, evaluated strictly (no jsonschema dependency)."""
    if not isinstance(doc, dict):
        return ["not an object"]
    errors = []
    props = schema["properties"]
    if schema.get("additionalProperties") is False:
        errors += [f"unknown field {k}" for k in doc if k not in props]
    errors += [f"missing {k}" for k in schema["required"] if k not in doc]
    if not any(all(k in doc for k in alt["required"]) for alt in schema["anyOf"]):
        errors.append("anyOf: no game identifier")
    for key, rule in props.items():
        if key not in doc:
            continue
        v = doc[key]
        if rule["type"] == "integer":
            if type(v) is not int:
                errors.append(f"{key}: not an integer")
                continue
        elif not isinstance(v, str):
            errors.append(f"{key}: not a string")
            continue
        if "const" in rule and v != rule["const"]:
            errors.append(f"{key}: const")
        if "minLength" in rule and len(v) < rule["minLength"]:
            errors.append(f"{key}: minLength")
        if "maxLength" in rule and len(v) > rule["maxLength"]:
            errors.append(f"{key}: maxLength")
        if "pattern" in rule and not re.search(rule["pattern"], v):
            errors.append(f"{key}: pattern")
        if "not" in rule and re.search(rule["not"]["pattern"], v):
            errors.append(f"{key}: not.pattern")
    return errors


def check_sidecar_contract() -> None:
    schema = json.loads((ROOT / "schemas" / "pack" / "sidecar.schema.json").read_text(encoding="utf-8"))
    assert schema["$id"] == "https://schemas.onehundo.org/v0.1.0/pack/sidecar.schema.json"
    assert schema["additionalProperties"] is False and schema["required"] == ["schema_version"]
    assert schema["properties"]["schema_version"]["const"] == 1
    base = ROOT / "conformance" / "fixtures" / "sidecar"
    valid = sorted((base / "valid").glob("*.sidecar.json"))
    invalid = sorted((base / "invalid").glob("*.sidecar.json"))
    assert valid and invalid, "sidecar fixtures missing"
    for f in valid + invalid:
        expect_ok = f.parent.name == "valid"
        errors = _sidecar_schema_errors(json.loads(f.read_text(encoding="utf-8")), schema)
        assert (not errors) == expect_ok, f"{f.name}: schema verdict {errors or 'valid'} disagrees with fixture folder"
        run_validator("auto", f, expect_ok=expect_ok)

    with tempfile.TemporaryDirectory() as td:
        doc = b'{"schema_version":1,"recomp_game_id":"banjorecomp"}'
        at_limit = Path(td) / "at_limit.sidecar.json"
        at_limit.write_bytes(doc.ljust(SIDECAR_MAX_BYTES, b" "))
        run_validator("sidecar", at_limit, expect_ok=True)
        oversized = Path(td) / "oversized.sidecar.json"
        oversized.write_bytes(doc.ljust(SIDECAR_MAX_BYTES + 1, b" "))
        run_validator("sidecar", oversized, expect_ok=False)
    print(f"[OK] Verified {len(valid)} valid and {len(invalid) + 1} rejected onehundo.sidecar.json cases (schema and validator agree)")


def check_example_pack() -> None:
    """The adoption kit's example pack (docs/integrations/ports-and-recomps.md) must pass --strict."""
    src = ROOT / "reference" / "examples" / "port_quickstart_pack"
    with tempfile.TemporaryDirectory() as td:
        archive = Path(td) / "example.port_quickstart.onehundo"
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as zf:
            for f in sorted(p for p in src.rglob("*") if p.is_file()):
                zf.write(f, f.relative_to(src).as_posix())
        for args in (["pack"], ["pack", "--strict"]):
            res = subprocess.run([str(VALIDATOR_BIN), *args, str(archive)], capture_output=True, text=True, check=False)
            assert res.returncode == 0, f"example pack failed {' '.join(args)}:\n{res.stderr}"
    print("[OK] Verified reference/examples/port_quickstart_pack passes pack and pack --strict")


def main() -> int:
    check_json_schemas()
    check_openapi_spec()
    check_schema_bounds()
    check_markdown_links()
    check_fixtures_and_security()
    check_pack_signatures()
    check_official_keyring()
    check_trust_classification()
    check_pack_index()
    check_profile_summary()
    check_sidecar_contract()
    check_example_pack()
    print("ALL CONFORMANCE CHECKS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
