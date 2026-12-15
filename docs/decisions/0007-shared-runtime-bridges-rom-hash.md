# ADR-007: Shared-Runtime Bridges Identify the Game by ROM Hash

- **Status:** Accepted (2026-12-15, with the publish strategy: pack-named ranges, Decision 8)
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

8. **A bridge publishes only the ranges the matched pack names.** When a Plane A session matches a pack with an enabled memory profile, the daemon:
   * lays the pack's `profiles.memory.regions` out in order, back to back (`region_id` = index, offset = sum of the sizes before it, as the RetroArch path does);
   * lists them in `HELLO_ACK` as `"memory_regions":[{"region_id","guest_base_address" (hex string),"size_bytes","offset_in_payload"}]`;
   * does this only when there are at most 32 regions and their total fits one snapshot slot (64 KiB); otherwise it lists none and logs why.

   The bridge reads them with `onehundo_arena_get_requested_regions` and, each frame, copies each range in guest byte order to its `offset_in_payload` in one slot. It registers one region (`region_id` 0, offset 0) only to map the arena. With no ranges listed (no pack, or HELLO_ACK not yet read), the bridge publishes nothing. Additive: `HELLO_ACK` and the SDK gain fields and a function; `0.1.0` stays.

## Measurements behind Decision 8 (2026-12-15)

Raw costs on a Ryzen 5 3600 with cache pollution between measurements (local PoC, `OneHundo-poc/r5-measure`):

* **Bridge:** copy + byte-swap per frame of 8 MiB: p50 1.45 ms, p99 2.09 ms. Of ~6 KiB in three ranges: 0.002 ms.
* **Daemon:** `to_vec` of 8 MiB: 1.46 ms. Its bitwise CRC-32 of 8 MiB: 68.9 ms.
* **Slots:** reference slots hold 64 KiB.

A full region per frame would need an ABI change plus a faster or skipped CRC. Ranges cost microseconds on both sides and fit today's slots. A lower publish rate was not chosen: it fixes neither the slot size nor per-frame hit-count semantics. In-game frame-time impact is to be measured once a bridge and the owner's own game image are ready.

## Consequences

- One bridge per runtime family; each further game costs a pack, not code.
- Callers built against the earlier header keep working with no change, and so do existing tests.
- Hashes in `HELLO` are of the player's own game image; no image or ROM content is sent or stored.
