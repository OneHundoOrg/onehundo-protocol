# ADR-003: TRUSTED vs. SELF_REPORTED Trust Classification

- **Status:** Accepted
- **Date:** 2026-11-29
- **Deciders:** OneHundo owner (Phase 4, step 2)
- **Amended by:** ADR-005 (Plane B producer allowlist, rule 6)

---

## Context

Players and events need one plain answer per unlock: can it be trusted, or is it self-reported? The protocol already has four orthogonal dimensions (`progression_mode`, `trust_tier`, `evidence_class`, `verification_state`) that must never be collapsed, and ADR-002 added pack signature verification. Neither alone says whether an unlock came from a live game running a pack a trusted publisher signed.

## Decision

1. Add a **derived** label `trust_classification` (`TRUSTED` | `SELF_REPORTED`) and an `EventProvenance` object (`source_kind`, pack id/version/SHA-256, pack verification, key id and fingerprint). Both are optional and additive on `SyncEventEnvelope`; `SyncEventResult` and `AchievementProgressionEntry` carry the platform's value; Plane C records may only say `SELF_REPORTED`. Producers' Plane B `semantic-event` stays unchanged: games never classify themselves.
2. Daemon rule: `TRUSTED` only for live runtime evidence (`DIRECT_INTEGRATION_EVENT` / `RUNTIME_OBSERVED`, not `OBSERVATION_IMPORT`) from a `VERIFIED_TRUSTED_KEY` pack, in a known session with no fair-play violation, not `REJECTED`. Everything else is `SELF_REPORTED` (`instructions/server-and-ecosystem.md` §4.2).
3. Platform rule: the daemon's value is advisory. The platform re-derives `TRUSTED` against its own registered pack (matching `pack_id` + `pack_sha256`) and its own keyring, and never upgrades `SELF_REPORTED` (§4.3).
4. The four dimensions are untouched; `trust_tier` keeps its three values.

## Consequences

- Conformance: `conformance/fixtures/trust/classification-cases.json` (18 cases, reference `conformance/tests/trust_classification.py`) and `conformance/fixtures/sync/trust-envelopes.json`.
- A daemon still runs on the player's machine: `TRUSTED` proves the pack's publisher and the evidence path, not that the player didn't modify the daemon. Attested builds belong to the later `COMPETITIVE` lane.
- How the platform counts `TRUSTED` unlocks (events yes, Mastered no) is an OAP rule in `onehundo-platform/spec/`, not a protocol rule.
