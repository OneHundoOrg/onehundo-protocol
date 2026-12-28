# ADR-008: Compact Desktop Profile Read (`GET /v1/profile`)

- Status: **accepted** (2026-12-28)
- Relates to: `schemas/sync/openapi.yaml`, `conformance/fixtures/sync/profile.json`, `onehundo-agent` `PLAN.md` `#20`

## Context

The native desktop app (`onehundo-desktop`) replaces its `Status` tab with a compact `Profile` view showing only currently relevant information: the pinned active game card, a minimal sync/status line, and the latest recent unlocks (up to 10). Players should not need to open a browser just to see their latest unlocks across synced platforms, and the desktop app should work offline by caching its last valid answer and falling back to local SQLite `trophy_state`.

## Decision

Add an additive, authenticated endpoint `GET /v1/profile` to OpenAPI `/v1`:

* **Auth & caching:** Requires `DeviceBearerAuth`. Responses carry `Cache-Control: private, no-cache`, `Vary: Authorization`, and `ETag` (supporting `If-None-Match` → `304`). Private player data must never enter shared caches.
* **Payload (`ProfileSummaryResponse`):** Intentionally minimal—only `username` (`string | null`), `display_name` (`string | null`), and `recent_unlocks` (max 10 items: `game_id`, `game_title`, `edition_id`, `achievement_id`, `achievement_title`, `unlocked_at` preserving original precision or `null`, and plain `provenance_label`).
* **Backward compatibility:** Strictly additive; keeps API version `0.1.0`.

## Consequences

* Desktop clients learn the player's latest cross-platform unlocks and handle without fetching the full web profile or games library.
* Signed-out or offline clients seamlessly display the cached `profile.json` (`0600`) or local `trophy_state`.
