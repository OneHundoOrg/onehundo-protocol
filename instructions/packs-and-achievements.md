# Packs & Achievements Specification

This document details the bundle layout, manifest schema, runtime profiles, and achievement definitions for `.onehundo` packs.

---

## 1. Archive Structure

A `.onehundo` archive is an uncompressed or deflate-compressed ZIP archive containing:

```text
package.onehundo
├── manifest.json
├── achievements/
│   ├── main.json
│   └── dlc.json
├── rules/
│   ├── save.json              (Optional declarative Plane C save-file rules)
│   └── custom_eval.wasm       (Optional WASM sandbox logic)
└── assets/
    └── icons/
        ├── ach_001.png
        └── ach_002.png
```

---

## 2. Manifest Schema (`manifest.json`)

The manifest identifies the game release, supported runtime profiles, matchers, and metadata:

### Key Sections:
- **`manifest_version`**: Must be `"0.1.0"` for the provisional release.
- **`canonical_game_id`**: Universal identifier (e.g., `"sony.bloodborne"`, `"nintendo.snes.smw"`).
- **`matchers`**: Multiple identity matchers allowing matching across ROMs, native builds, launchers, OSes, and releases (each supporting optional `os` and `launcher` scope filters):
  - `rom_hash`: SHA-256 or MD5 hash of ROM file (Plane A).
  - `recomp_game_id`: Identifier used by static recompilation runtimes.
  - `build_id`: Executable build fingerprint or git commit hash (Plane B).
  - `platform_id`: Platform app ID (e.g., Steam AppID, PSN Title ID, GOG product ID).
  - `sidecar_uuid`: Explicit UUID embedded into game configs or mods.
  - `asset_archive_hash`: SHA-256 hash of core game archive files.
  - `executable`: Game/recomp executable filename or relative suffix (e.g., `bbport.exe`, `soh.appimage`).
  - `app_id`: Launcher/store/recomp/emulator application ID (e.g., Playnite, LaunchBox, Steam, Flatpak, Android package ID).
  - `save_path_glob`: Relative or OS-scoped save file glob pattern identifying fractured forks or launcher save directories.
  - **Launcher scope on `executable`:** an `executable` matcher that sets `launcher` names that launcher's own binary (e.g. OpenGOAL's `gk` with `launcher: "opengoal"`) and matches only queries that carry the same launcher; a query without a launcher never matches it. Name such binaries exactly (`gk`, `gk.exe`), never with a broad glob like `*gk*`, which also matches unrelated system processes (`pkgkitd`). Other matcher types keep `launcher` as an optional filter.
- **`profiles`**: Object of runtime profiles supported by this pack:
  - `memory`: Memory arena configuration, region definitions, memory offsets, and optional `retroarch` network command hints (`use_network_cmd`, `core_name`, `content_crc`, `poll_interval_ms`).
  - `semantic`: Semantic event schemas, stat definitions, target thresholds, and optional `rules_file` (e.g. `achievements/default.json`, `{"rules": [...]}`). An `UNLOCK_REQUEST` whose key is a manifest achievement ID unlocks it without a rule. An `UNLOCK_REQUEST` rule with a `key` is an alias: an event with that key unlocks the rule's `achievement_id`, so a pack can retire an ID that older runtimes still send (`{"achievement_id": "a35", "event": "UNLOCK_REQUEST", "key": "d01"}`). A key that matches neither unlocks nothing.
  - `observation`: Save file scan paths (`watch_paths`), source descriptors, and optional `rules_file` (e.g. `rules/save.json` validated against `save-rules.schema.json`) for declarative binary/JSON/INI/key-value save evaluation.
- **`achievements`**: Summary list of achievement IDs, titles, descriptions, and point values.
- **`signature`**: Optional Ed25519 publisher signature over the manifest and every other archive file (§4). Absent = unsigned.

---

## 3. Achievement Definition Structure

Each entry in the manifest's `achievements` array (`achievement_definition` in `manifest.schema.json`) includes:
- **`canonical_achievement_id`**: Unique identifier within the pack (e.g., `"defeat_cleric_beast"`), matching `^[a-z0-9][a-z0-9._-]{1,127}$`.
- **`title`**: Human-readable name.
- **`description`**: Objective description.
- **`points`**: Integer 0–1000.
- **`supported_modes`**: Modes the achievement can unlock in (`STANDARD`, `ENCORE`, `SPECTATOR`).
- **`minimum_trust_tier`**: Trust tier needed for a `VERIFIED` state (`LOCAL`, `VERIFIED_INTEGRATION`, `COMPETITIVE`).
- Optional **`hidden`**, **`icon_path`** (under `assets/`) and **`oap_achievement_id`**.

Triggers live in each profile's `rules_file`, not in the achievement entry:
  - Plane A (`profiles.memory`): `{"memory_rules": [...]}` with memory addresses, comparison operators, hit counts, resets (shared-memory or RetroArch network command polling).
  - Plane B (`profiles.semantic`): `{"rules": [...]}`, e.g. `{"achievement_id": "ach_bosses", "event": "STAT_INC", "stat": "bosses_killed", "op": ">=", "threshold": 1}` (see §2 and `docs/integrations/ports-and-recomps.md` §3.1).
  - Plane C (`profiles.observation`): declarative save file rules (`rules/save.json`: binary offsets/bitflags, JSON dot-paths, INI/key-value keys, magic signatures) evaluated as `LOCAL` / `LOCALLY_OBSERVED` / `UNVERIFIED`.

---

## 4. Pack Signatures (Ed25519 over RFC 8785 JCS)

A pack may carry one `signature` object in `manifest.json` (`signature_block` in `schemas/pack/manifest.schema.json`):

```json
"signature": {
  "alg": "ed25519",
  "key_id": "onehundo-packs-2027",
  "signer_public_key": "<64 lowercase hex chars: 32-byte Ed25519 public key>",
  "canonicalization": "rfc8785-jcs",
  "signed_at": "2026-11-29T00:00:00Z",
  "sig": "<128 lowercase hex chars: 64-byte Ed25519 signature R || S>"
}
```

### 4.1 Signing input

```text
message        = "onehundo:pack:v1" || 0x00 || UTF-8( JCS(signing_object) )
signing_object = {
  "entries":   { "<archive path>": "<lowercase hex SHA-256 of the entry bytes>", ... },
  "manifest":  <manifest.json, parsed, with the top-level "signature" member removed>,
  "signature": <the signature object with its "sig" member removed>
}
sig            = Ed25519-Sign(private_key, message)        (RFC 8032, pure Ed25519, no context)
```

- **JCS** is RFC 8785: object members sorted by UTF-16 code units, no insignificant whitespace, ECMAScript number formatting, minimal string escaping. The manifest is canonicalized from its parsed value, so formatting and key order in `manifest.json` don't matter.
- **`entries`** lists every file in the archive except `manifest.json` (directory entries are skipped), so rules files, WASM modules and icons are bound by digest. A pack with no other files signs `"entries": {}`.
- **`signature` minus `sig`** binds `alg`, `key_id`, `signer_public_key`, `canonicalization` and `signed_at` to the signature, so none can be swapped after signing.
- The fixed prefix `onehundo:pack:v1\0` separates pack signatures from any other use of the same key.

### 4.2 Verification

Consumers MUST use strict Ed25519 verification (reject `S >= L`, non-canonical point encodings, small-order public keys and small-order `R`; for example `ed25519-dalek` `verify_strict`). A verifier classifies a pack as exactly one of:

| Status | Meaning |
|---|---|
| `VERIFIED_TRUSTED_KEY` | Signature verifies, and `signer_public_key` and `key_id` both match one entry in the verifier's keyring (`schemas/pack/trusted-keys.schema.json`). |
| `VERIFIED_UNKNOWN_KEY` | Signature verifies, but the key isn't in the keyring (or its `key_id` differs). Integrity only; says nothing about the publisher. |
| `UNSIGNED` | No `signature` object. Normal for local and draft packs, which stay loadable. |
| `INVALID_SIGNATURE` | A `signature` object is present but fails: unsupported `alg`/`canonicalization`, bad hex or length, a non-canonical key, or a signature that doesn't verify (tampered manifest or entry). Never treated as signed. |

Pack verification is orthogonal to the four event dimensions: it never sets or raises `trust_tier`, `evidence_class` or `verification_state`. A locally authored or unsigned pack keeps its `LOCAL` / self-reported classification.

### 4.3 Conformance

`conformance/fixtures/packs/signed/` holds a valid, a tampered-manifest, a tampered-entry, a bad-signature and a malformed-signature pack, a keyring (`trusted-keys.json`) and the expected outcome of each (`expected.json`). They are signed with the published RFC 8032 §7.1 TEST 1 key, which no client may trust by default. `conformance/tests/pack_signature.py` is a dependency-free reference (JCS, strict Ed25519 verify) and `conformance/tests/make_signed_fixtures.py` regenerates the fixtures. `onehundo-validate` checks the block's structure only; it has no crypto dependency.

Production publishers use `tools/sign_pack.py` with an operator-supplied Ed25519 PEM key and OpenSSL. `sign` writes the signature into the archive; `verify` validates it and emits a registration record with the complete archive SHA-256 and `entry_digests`. The tool never accepts a key as a command-line value or writes key material. The conformance reference implementation is imported only for canonicalization and must never be used to hold a production private key.

The official OneHundo publisher key is governed by [ADR-004](../docs/decisions/0004-official-publisher-key-lifecycle.md): mint offline, keep private material outside git and server environments, use unique non-reusable key IDs, overlap trust during rotation, and revoke compromised keys across maintained keyrings. The platform registration command verifies the registration record against its active trusted keyring before updating an existing curated pack row. `entry_digests` must match every archive entry except `manifest.json`; `pack_sha256` is the hash of the whole archive.

Published official keys are in [`keyring/trusted-keys.json`](../keyring/trusted-keys.json), the reference copy of the keyrings the client and platform ship. Public keys only. `onehundo-official-2026-12` signs packs and nothing else: app releases use a separate key with its own domain prefix (ADR-004 §1).
