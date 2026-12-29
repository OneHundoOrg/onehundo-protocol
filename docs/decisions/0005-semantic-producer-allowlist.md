# ADR-005: Plane B Producer Allowlist for TRUSTED

- **Status:** Accepted (owner, 2026-12-02; shelved the same day, landed 2026-12-14); client and platform follow in the same synchronized update
- **Date:** 2026-12-02, landed 2026-12-14
- **Deciders:** OneHundo owner
- **Amends:** ADR-003

---

## Context

A pack's `profiles.semantic.producer_ids` names the runtimes allowed to report its Plane B events. Under ADR-003 a live Plane B event from a signed pack was `TRUSTED` in a clean session whatever its `producer_id`: an undeclared producer, or any producer on a pack whose semantic profile is disabled or absent, was journaled `PENDING` yet still `TRUSTED`. An isolated smoke run on 2026-12-02 showed it. The sync envelope also did not say which plane an event came from, so the platform could not tell Plane A from Plane B: a producer chooses its own `evidence_class`.

## Decision

1. **Rule 6** (`instructions/server-and-ecosystem.md` §4.2): a Plane B (`SEMANTIC_EVENT`) event qualifies for `TRUSTED` only when the matched pack has `profiles.semantic.enabled: true` and the event's `producer_id` is in `profiles.semantic.producer_ids`. Otherwise it is `SELF_REPORTED`. A pack without a semantic profile, or with it disabled, gives no producer `TRUSTED` Plane B unlocks. Plane A (`MEMORY_ARENA`) events are unaffected.
2. **Plane signal:** `EventProvenance` gains an optional `ingestion_plane` (`MEMORY_ARENA` | `SEMANTIC_EVENT`), set by the daemon on every `LIVE_RUNTIME` event. It is additive: daemons before ADR-005 omit it. The plane decides, not the `evidence_class`.
3. **Platform (§4.3):** rule 6 is checked against the registered pack's manifest. A missing `ingestion_plane` counts as `SEMANTIC_EVENT`, so older daemons' listed producers stay `TRUSTED` and unlisted ones are downgraded. The platform still never upgrades.
4. Events already stored are not reclassified.

## Consequences

- Conformance: `classification-cases.json` has 25 cases (7 for this rule) with `producer_id` and `pack_semantic`. The reference `trust_classification.py` applies rule 6 on both sides. `trust-envelopes.json` carries `ingestion_plane` and rejects `EXTERNAL_OBSERVATION`.
- Client: `daemon/core/trust.rs` takes the plane and producer authorization; provenance carries `ingestion_plane`. Platform: `src/onehundo/trust.ts` and `types.ts` mirror it.
- Packs that should give Plane A and Plane B unlocks need no change. A Plane A producer is never checked against `producer_ids`.
- As with ADR-003, a modified daemon can still claim any plane. `TRUSTED` attests the pack's publisher and the declared evidence path, not the daemon binary (`COMPETITIVE` lane).

## Amendment (2026-12-29): Plane A requires `profiles.memory.enabled`

Under the original ADR-005 wording, Plane A (`MEMORY_ARENA`) bypassed rule 6 entirely. A Plane B-only pack signed by a trusted key therefore accepted a forged `ingestion_plane: "MEMORY_ARENA"` claim as `TRUSTED` even though the pack never opted into memory evaluation.

Rule 6 now also requires a Plane A (`MEMORY_ARENA`) event's matched pack to have `profiles.memory.enabled: true`. Plane A remains exempt from `profiles.semantic.producer_ids`. Conformance adds `pack_memory` to `classification-cases.json` (`plane_a_memory_disabled` and `plane_a_no_memory_profile`, 30 cases total). `onehundo-platform` enforced this first (`src/onehundo/trust.ts::memoryProfileAllowed`, security audit F-01); protocol and client mirror it here.
