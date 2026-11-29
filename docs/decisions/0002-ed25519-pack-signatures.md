# ADR-002: Ed25519 Pack Signatures over RFC 8785 JCS

- **Status:** Accepted
- **Date:** 2026-11-29
- **Deciders:** OneHundo owner (Phase 4, pack authenticity)

---

## Context

`manifest.schema.json` has carried a placeholder `signature` block (`algorithm`, `key_id`, `signature_base64`, `signed_at`) since 0.1.0, but it defined no signing input, no shipped pack used it, and no consumer verified it. Phase 4 needs real authenticity checks for community and platform-published packs, while unsigned local packs must keep working.

## Decision

1. Replace the placeholder with `signature_block` = `alg` (`ed25519`), `key_id`, `signer_public_key` (32 bytes, lowercase hex), `canonicalization` (`rfc8785-jcs`), `signed_at`, `sig` (64 bytes, lowercase hex). This is a breaking change to an unused block, approved by the owner; no shipped or fixture pack carried the old fields.
2. The signed message is `"onehundo:pack:v1" || 0x00 || JCS({"entries", "manifest", "signature"})`: the manifest without `signature`, the SHA-256 of every other archive file, and the signature block without `sig` (`instructions/packs-and-achievements.md` §4). Binding entries stops a valid manifest signature from vouching for swapped rules files; binding the block's metadata stops `key_id`/`signed_at` substitution.
3. Verifiers use strict Ed25519 and report one of `VERIFIED_TRUSTED_KEY`, `VERIFIED_UNKNOWN_KEY`, `UNSIGNED`, `INVALID_SIGNATURE`. Trust needs both public key and `key_id` to match a keyring entry (`trusted-keys.schema.json`).
4. Verification status is orthogonal to `trust_tier`, `evidence_class` and `verification_state`; unsigned packs stay loadable as `LOCAL`.
5. Hex rather than base64: one canonical encoding per value, checkable by a schema pattern.

## Consequences

- `onehundo-validate` checks structure only (it stays dependency-free); `conformance/tests/pack_signature.py` is the pure-Python crypto reference used by `run_conformance.py`.
- `onehundo-client` verifies at load time and exposes the status; `onehundo-platform`'s hand-written manifest mirror (`src/onehundo/{types,validate}.ts`) must follow this shape.
- Key distribution, revocation and the official OneHundo publisher key are not decided here.
