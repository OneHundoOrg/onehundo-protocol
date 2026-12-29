# Server & Ecosystem Specification

This document defines the cloud synchronization contracts, device registration semantics, and pack distribution protocols between `onehundo-client` and `onehundo-platform`.

---

## 1. Cloud Synchronization Architecture

`onehundo-client` communicates with `onehundo-platform` over HTTPS using OpenAPI 3.1 REST contracts.
The local daemon buffers events offline and synchronizes them opportunistically.

```text
+-------------------+                        +---------------------+
|  onehundo-client  |                        |  onehundo-platform  |
+-------------------+                        +---------------------+
          |                                             |
          |  POST /v1/devices/register                  |
          |-------------------------------------------->|
          |  200 OK (device_token, capabilities)        |
          |<--------------------------------------------|
          |                                             |
          |  GET /v1/packs/resolve?rom_hash=...         |
          |-------------------------------------------->|
          |  200 OK (manifest, pack_url, signature)    |
          |<--------------------------------------------|
          |                                             |
          |  GET /v1/packs/index (public; ADR-006)      |
          |-------------------------------------------->|
          |  200 OK (newest public version per pack)    |
          |<--------------------------------------------|
          |                                             |
          |  POST /v1/sync/events                       |
          |  (batch of committed journal entries)       |
          |-------------------------------------------->|
          |  200 OK (receipt_status, acceptance_status) |
          |<--------------------------------------------|
```

---

## 2. Ingestion Receipt vs. Acceptance

To maintain strong decoupling between network ingestion and verification policy:

### Receipt Status (`receipt_status`):
- `RECEIVED`: The platform ingested the event batch and wrote it durably to disk or ingest queues.
- `DUPLICATE`: The event batch has already been received previously.

### Acceptance Status (`acceptance_status`):
- `ACCEPTED`: The progression event satisfied all verification rules and has updated canonical user profile stats.
- `PENDING_REVIEW`: The event requires asynchronous anti-cheat heuristics, manual review, or competitive quorum.
- `REJECTED`: The event failed signature validation, exceeded speedrun bounds, or violated trust tier policy.

---

## 3. Idempotency & Batching

- All batch sync requests carry a unique `client_batch_id` (UUID).
- Individual events inside the batch maintain their `producer_id + session_id + sequence_number` composite key.
- Re-transmitting an already acknowledged batch returns `receipt_status: DUPLICATE` with the existing acceptance results.

---

## 4. Trust Classification (`TRUSTED` vs. `SELF_REPORTED`)

`trust_classification` is a derived, two-way label (`common/dimensions.schema.json`, OpenAPI `TrustClassification`). It is not a fifth dimension: it never sets or changes `progression_mode`, `trust_tier`, `evidence_class` or `verification_state`, and those keep their own meaning.

### 4.1 Provenance

The daemon attaches `provenance` (OpenAPI `EventProvenance`) to every synced event:

- `source_kind`: `LIVE_RUNTIME` (Plane A memory evaluation or Plane B semantic events from a running game), `FILE_IMPORT` (Plane C save, trophy or export files read from disk, e.g. Longshot `progress.sav`, `trophies.jsonl`), `MANUAL` (records handed to the daemon by a person or tool).
- When a pack was matched: `pack_id`, `pack_version`, `pack_sha256` (archive digest), `pack_verification` (§4.2 of `packs-and-achievements.md`), and `pack_key_id` / `pack_key_fingerprint` when the pack carries a signature whose key decodes.
- For `LIVE_RUNTIME`: `ingestion_plane`, `MEMORY_ARENA` (Plane A) or `SEMANTIC_EVENT` (Plane B) (ADR-005). Daemons before ADR-005 omit it; it then counts as `SEMANTIC_EVENT`.

### 4.2 Daemon rule

An event is `TRUSTED` only when **all** hold; otherwise it is `SELF_REPORTED`:

1. `source_kind` is `LIVE_RUNTIME` and `event_kind` is not `OBSERVATION_IMPORT`;
2. `evidence_class` is `DIRECT_INTEGRATION_EVENT` or `RUNTIME_OBSERVED`;
3. the matched pack's verification is `VERIFIED_TRUSTED_KEY`;
4. the event belongs to a known session with no fair-play violation (save-state load, cheat or debug toggle, excessive `FRAME_GAP`; runtimes report them with `ONEHUNDO_SIGNAL_SAVE_STATE_LOAD`, `ONEHUNDO_SIGNAL_CHEAT_TOGGLE` and `ONEHUNDO_SIGNAL_FRAME_GAP`, `client-and-ipc.md` §5), whatever its `trust_tier`;
5. `verification_state` is not `REJECTED`;
6. for a Plane B (`SEMANTIC_EVENT`) event, the matched pack enables `profiles.semantic` and lists the event's `producer_id` in `profiles.semantic.producer_ids` (ADR-005). A pack without that profile, or with it disabled, gives no producer `TRUSTED` Plane B unlocks. For a Plane A (`MEMORY_ARENA`) event, the matched pack enables `profiles.memory` (`profiles.memory.enabled: true`; ADR-005 amendment, 2026-12-29), so a Plane B-only pack cannot qualify as `TRUSTED` by claiming `MEMORY_ARENA`. The plane decides, not the `evidence_class` a producer claims; Plane A remains exempt from `profiles.semantic.producer_ids`.

Plane C records are always `SELF_REPORTED` (`observation-record.schema.json` allows only that value). Rows journaled before this rule existed have no provenance and are `SELF_REPORTED`.

### 4.3 Platform rule

The daemon runs on the player's machine, so its value is advisory. The platform stores the claim as sent and derives its own value: `TRUSTED` only when the daemon sent `TRUSTED`, rules 1, 2 and 5 hold, rule 6 holds against the registered pack's manifest (plane from `provenance.ingestion_plane`, `SEMANTIC_EVENT` when absent), the event is `ACCEPTED`, `provenance.pack_id` and `provenance.pack_sha256` equal a server-registered pack for that `canonical_game_id`, and the platform's own verification of that pack's signature (registered manifest + entry digests, platform keyring) is `VERIFIED_TRUSTED_KEY`. The platform never upgrades `SELF_REPORTED`. `SyncEventResult.trust_classification` and `AchievementProgressionEntry.trust_classification` carry the platform's value.

Earliest unlock times are kept per classification and never mixed: `AchievementProgressionEntry.earliest_trusted_at` and `earliest_self_reported_at`. A later `TRUSTED` unlock never takes an earlier `SELF_REPORTED` time, and once there is a `TRUSTED` unlock, `unlocked_at` is the earliest `TRUSTED` time. When an event is the first `TRUSTED` unlock of an achievement that was only `SELF_REPORTED` until then, `SyncEventResult.upgraded_to_trusted` is `true`. `newly_unlocked` marks the first unlock of any kind. Clients celebrate both the same way. Raw events stay stored as received.

### 4.4 Conformance

`conformance/fixtures/trust/classification-cases.json` lists inputs with the expected daemon and platform values; `conformance/tests/trust_classification.py` is the reference and `run_conformance.py` checks it. `conformance/fixtures/sync/trust-envelopes.json` holds request bodies with `trust_classification` and `provenance`, checked against the OpenAPI envelope.
