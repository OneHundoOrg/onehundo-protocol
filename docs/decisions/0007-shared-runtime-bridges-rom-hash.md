# ADR-007: Shared-Runtime Bridges Identify the Game by ROM Hash

- **Status:** Proposed (owner approved the plan 2026-12-15; the contract waits on the owner's acceptance)
- **Date:** 2026-12-15
- **Deciders:** OneHundo owner

## Context

A static-recompilation runtime (N64ModernRuntime, ReXGlue) runs many games. A bridge written once inside the runtime should serve every game built on it, so the per-game knowledge lives in packs, not code (roadmap R5). The runtime does not know OneHundo's `canonical_game_id`, but it does hold the game image the player supplied and already checks it.

The daemon already matches packs by `rom_hash` (second in precedence after `sidecar_uuid`) and reads `rom_hash` from `HELLO`, but `onehundo_client_config_t` had no field for it, so the reference SDK could not send one. `onehundo_init` also required `canonical_game_id` and an exact `sizeof` config.

## Decision

1. `onehundo_client_config_t` gains `const char *rom_hash`, appended after `ipc_endpoint_path`. This is additive: `ONEHUNDO_API_VERSION` stays `0.1.0`.
2. `onehundo_init` accepts the full config size and `ONEHUNDO_CLIENT_CONFIG_SIZE_V0` (the size before `rom_hash`), with a matching `struct_size`. A V0 caller's `rom_hash` reads as `NULL`. Any other size is `ONEHUNDO_ERR_SIZE_MISMATCH`.
3. When set, `rom_hash` is 16–128 hex digits, else `ONEHUNDO_ERR_INVALID_ARGUMENT`. A bridge sends the lowercase SHA-256 of the game image the runtime verified, never a hash of the runtime itself. Packs name that hash with a `rom_hash` matcher.
4. With `rom_hash` set, `canonical_game_id` may be `NULL` or empty; `HELLO` then carries `"canonical_game_id":""` and `"rom_hash":"…"`. Without `rom_hash`, `canonical_game_id` stays required and `HELLO` is unchanged. `producer_id` is always required.
5. The daemon resolves such a session by `rom_hash` alone. No pack for that hash means "no pack matched". The runtime's name never selects a pack; it belongs in `producer_id` and provenance (root `AGENTS.md` §4.6).
6. Trust is unchanged (ADR-003, ADR-005). Plane A sessions need a `VERIFIED_TRUSTED_KEY` pack and no fair-play violation. A bridge reports a gameplay-altering runtime mod, input automation, or a cheat/debug feature with `ONEHUNDO_SIGNAL_CHEAT_TOGGLE`, and skipped snapshots with `ONEHUNDO_SIGNAL_FRAME_GAP`.
7. Pack memory rules are original work: written from public sources (decompilation symbols) and checked against a running game. RetroAchievements trigger logic is not reused; its terms reserve it.

## Open: how a bridge publishes memory (measurement gate)

The reference arena ring has 4 slots of 64 KiB (`ONEHUNDO_RING_SLOT_CAPACITY`), and N64 RDRAM is 4–8 MiB, kept by recomps as host-order 32-bit words. There are three ways to publish:

- the full region each frame, which needs a larger slot;
- only the ranges a pack names, which needs the daemon to tell the bridge;
- a lower rate.

Each changes cost, rule semantics (hit counts per frame), or the protocol. None is chosen here. A measurement-only bridge first records the per-frame copy/byte-swap cost (p50/p99/max), frame-time impact, and daemon read cost. The owner chooses from those numbers, and that choice becomes an amendment to this ADR.

## Consequences

- One bridge per runtime family; each further game costs a pack, not code.
- Callers built against the earlier header keep working with no change, and so do existing tests.
- Hashes in `HELLO` are of the player's own game image; no image or ROM content is sent or stored.
