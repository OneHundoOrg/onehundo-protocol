# Ports, Decomps & Recomps Guide

For authors of native PC ports, decompilations and static recompilations (C, C++, Rust or anything that can call C). Your game reports gameplay facts through **Plane B**, the local daemon (`onehundod`) turns them into unlocks with a `.onehundo` pack, and nothing needs an account, a server or a network.

This kit has three parts:

1. **This guide:** integrate, test locally, and understand what makes an unlock Verified.
2. **[Pack Submission & Signing](pack-submission.md):** get your pack reviewed, signed by OneHundo and published.
3. **[Launcher Integration](launchers.md):** for launchers and build tools that start games without instrumenting them (`onehundo.sidecar.json`, loopback API).

Everything below matches the checked-in contracts: [`onehundo.h`](../../include/onehundo/onehundo.h), the [reference transports](../../reference/c/), [`manifest.schema.json`](../../schemas/pack/manifest.schema.json), [`sidecar.schema.json`](../../schemas/pack/sidecar.schema.json) and [`onehundo-validate`](../../tools/onehundo-validate/). The client today ships for Linux x86_64 only; the Win32 reference transport exists, a Windows daemon does not yet.

---

## 1. Quickstart

### 1.1 Build the SDK

The SDK is the header plus one reference transport. Vendor `include/onehundo/onehundo.h` and the files in `reference/c/` (or add this repository as a submodule) and compile one transport into your game:

| Transport | File | Use |
| :--- | :--- | :--- |
| POSIX | `reference/c/transport_posix.c` | Linux / macOS / BSD: Unix socket to `onehundod`, POSIX shared memory for Plane A. Link `-lrt` on Linux. |
| Win32 | `reference/c/transport_win32.c` | Named pipe `\\.\pipe\onehundo`. |
| Stub | `reference/c/transport_stub.c` | Headless unit tests: captures events in memory, talks to nothing. |

```bash
cmake -B build -S . && cmake --build build      # builds onehundo_posix / onehundo_stub and the examples
```

`onehundo.h` is strict ISO C99 with no OS headers and is also C++ clean, so it can be included from C++ or bound from Rust (`extern "C"`).

### 1.2 Integrate (fail-open)

```c
#include <onehundo/onehundo.h>

static onehundo_context_t *g_oh;

void oh_init(const char *session_uuid) {                      /* fresh UUID v4 every launch */
    onehundo_client_config_t cfg;
    onehundo_client_config_init(&cfg);                        /* LOCAL tier, STANDARD mode, Plane B */
    cfg.canonical_game_id = "example.port_quickstart";        /* your pack's canonical_game_id */
    cfg.producer_id       = "port_quickstart_pc";             /* listed in the pack's producer_ids */
    cfg.session_id        = session_uuid;
    if (onehundo_init(&g_oh, &cfg, sizeof(cfg)) != ONEHUNDO_OK) g_oh = NULL;
}

/* Anywhere in gameplay code; never check the result. */
if (g_oh) onehundo_state_observe(g_oh, "area", "town");
if (g_oh) onehundo_stat_set(g_oh, "coins", 12);
if (g_oh) onehundo_stat_inc(g_oh, "enemies_defeated", 1);
if (g_oh) onehundo_unlock_request(g_oh, "boss_down");

/* At exit. */
if (g_oh) { onehundo_shutdown(g_oh); g_oh = NULL; }
```

The complete, compilable version (with a UUID helper, a save-state hook and a SPECTATOR switch) is [`reference/examples/port_quickstart.c`](../../reference/examples/port_quickstart.c), built by CMake as `port_quickstart` and checked with `-std=c99 -pedantic -Wall -Wextra -Werror`. Its pack is [`reference/examples/port_quickstart_pack/`](../../reference/examples/port_quickstart_pack/).

| Call | Event | Pack rule it feeds |
| :--- | :--- | :--- |
| `onehundo_stat_set(ctx, key, value)` | `STAT_SET` | `{"event": "STAT_SET", "stat": key, "op": ">=", "threshold": N}` |
| `onehundo_stat_inc(ctx, key, delta)` | `STAT_INC` (delta may be negative) | same stat rule; the daemon keeps the running total |
| `onehundo_state_observe(ctx, key, value)` | `STATE_OBSERVE` | `{"event": "STATE_OBSERVE", "key": key, "value": "..."}` (`value` optional = any value) |
| `onehundo_unlock_request(ctx, id)` | `UNLOCK_REQUEST` | none needed when `id` is a manifest `canonical_achievement_id` |
| `onehundo_emit_lifecycle_signal(ctx, signal, gaps)` | `LIFECYCLE_SIGNAL` | fair-play input, see [§2.3](#23-fair-play-signals) |
| `onehundo_get_diagnostics(ctx, &diag, sizeof diag)` | none | `events_emitted`, `events_acked`, `events_dropped`, `is_connected`, `pending_queue_depth` |

Stat rules compare integers with `>=` (default), `>`, `==`, `<=`, `<` or `!=`, and a `STAT_SET`, `STAT_INC` or `STAT` rule fires on either stat event. Prefer `onehundo_unlock_request` with the manifest ID when the game itself knows the moment; use stats and states when the pack should own the threshold.

### 1.3 Fail-open and resilience guarantees

What the reference POSIX and Win32 transports do (constants in `transport_posix.c` / `transport_win32.c`):

- **No daemon, no failure.** `onehundo_init` returns `ONEHUNDO_OK` whether or not `onehundod` is running. It fails only on a bad config (`NULL`/empty `canonical_game_id` or `producer_id`, wrong `struct_size`, unsupported major version) or an allocation failure. Wrap every call in `if (g_oh)` and ignore return codes in gameplay code.
- **Never blocks the game thread.** The socket is non-blocking after connect and there is no background thread. A call costs one small JSON format and a send or a memory copy.
- **256-frame offline ring.** While the daemon is unreachable, events and lifecycle signals queue in memory (256 frames). When the ring is full the call returns `ONEHUNDO_ERR_QUEUE_FULL` and `events_dropped` counts it. The ring lives in your process: frames still queued when the game exits are lost.
- **Reconnect every 500 ms at most.** Your next `onehundo_*` call after a disconnect retries the connection no more than once per 500 ms, resends `HELLO` (and Plane A `ARENA_REGISTER`), then flushes the ring in order. A daemon restart mid-session needs nothing from you.
- **RFC 8259 escaping.** Every string you pass is escaped (`"`, `\`, control characters 0x00–0x1F) before it goes on the wire. A string too long for its buffer (event `key` over 255 escaped bytes, `state_observe` value over 1,023) returns `ONEHUNDO_ERR_BUFFER_TOO_SMALL` and nothing is sent.
- **Commit before ack.** The daemon writes each event to its SQLite journal before it sends `EVENT_ACK`; `events_acked` counts those acks.
- **One thread per context.** Calls are non-blocking, not thread-safe: use a context from one thread at a time (or one context per thread).
- **No network, no account.** The SDK only reaches the local daemon. The daemon evaluates packs and records unlocks with no login; `onehundod --offline` blocks every outbound request even when credentials are on disk.

### 1.4 Session IDs: one fresh UUID per launch

Pass a new UUID v4 in `cfg.session_id` every time you call `onehundo_init`. The daemon deduplicates on `(producer_id, session_id, sequence_number)` and the SDK restarts `sequence_number` at 1 on every init, so reusing a session ID makes the daemon drop the new run's events as duplicates. When `session_id` is `NULL`, the reference transports use the fixed ID `00000000-0000-4000-8000-000000000001`, which is only safe for tests. The daemon accepts a session ID of 36 characters in `8-4-4-4-12` hex form.

### 1.5 Let the daemon find your build: `onehundo.sidecar.json`

Write this file beside your binary (your build system can generate it) so `onehundod` recognises the game however it is launched, with no launcher glue:

```json
{ "schema_version": 1, "recomp_game_id": "port_quickstart", "executable": "port_quickstart", "save_dir": "saves" }
```

- `schema_version` is the integer `1`; one of `recomp_game_id` / `canonical_game_id` is required; no other fields than `launcher`, `executable` and `save_dir` are allowed.
- Files over 64 KiB (65,536 bytes) are ignored, and so is any file that breaks the schema (all or nothing).
- Set `executable` to your exact binary name (case-insensitive, no wildcards). It is required when the daemon finds the sidecar only through the process's working directory.
- `save_dir` (no NUL, no `..` segments) is relative to the sidecar's folder or absolute.
- Check it with `onehundo-validate sidecar onehundo.sidecar.json`.

Process scanning is Linux-only today. The full rules, and the `recomp_game_id` values bundled packs already match, are in the [Launcher Integration Guide](launchers.md#onehundosidecarjson). A sidecar identifies a game; it never changes trust.

---

## 2. How Verified (`TRUSTED`) achievements work

Every unlock carries a derived label, `trust_classification`: `TRUSTED` or `SELF_REPORTED` ([ADR-003](../decisions/0003-trust-classification.md)). On onehundo.org a `TRUSTED` unlock shows as **Verified** (source `onehundo_trusted`); everything else shows as **Self-reported**. Both are always shown; only the label differs.

### 2.1 Why the plane matters

| Plane | What it is | Can be `TRUSTED`? |
| :--- | :--- | :--- |
| **A**: memory arena | The emulator or recomp shares guest memory; the daemon evaluates the pack's memory rules on live frames (`RUNTIME_OBSERVED`). | Yes |
| **B**: semantic events | Your code calls `onehundo.h` while the game runs (`DIRECT_INTEGRATION_EVENT`). | Yes |
| **C**: external observation | The daemon reads save files, trophy folders or exports from disk (`LOCALLY_OBSERVED`). | **Never** |

Plane C is always `SELF_REPORTED`, by schema ([`observation-record.schema.json`](../../schemas/external-observation/observation-record.schema.json) allows no other value). A file on disk proves nothing about how it was made: it can be copied from another player, edited, or restored after a failed attempt. Planes A and B are evaluated while the game runs, in a session the daemon watches, so they can be trusted when everything else below holds.

### 2.2 The rule, in full

**On the player's daemon** (`instructions/server-and-ecosystem.md` §4.2), an event is `TRUSTED` only when all of these hold:

1. **Live evidence:** provenance `source_kind` is `LIVE_RUNTIME` (Plane A or B from a running game; not `FILE_IMPORT` or `MANUAL`), the event is not an `OBSERVATION_IMPORT`, and `evidence_class` is `DIRECT_INTEGRATION_EVENT` or `RUNTIME_OBSERVED`. Plane B events are `DIRECT_INTEGRATION_EVENT` by default; you set nothing.
2. **Signed pack:** the pack that judged the event verifies as `VERIFIED_TRUSTED_KEY`: a valid Ed25519 signature ([ADR-002](../decisions/0002-ed25519-pack-signatures.md)) by a key whose public key and `key_id` are both in the daemon's keyring. Only OneHundo signs with the official key; see [Pack Submission](pack-submission.md).
3. **Known, clean session:** the event arrived on a connection that opened a session with `HELLO` (every `onehundo_init` does), and that session has no fair-play violation ([§2.3](#23-fair-play-signals)). Events outside a known session are never `TRUSTED`.
4. **Not rejected:** `verification_state` is not `REJECTED`.

**On onehundo.org** (§4.3) the daemon's label is only a claim. The platform re-derives it and never upgrades `SELF_REPORTED`. It requires rules 1, 2 (by its own check) and 4, plus:

- the event is `ACCEPTED`: its `idempotency_key` equals `<producer_id>:<session_id>:<sequence_number>`; `occurred_at` lies between 2024-01-01T00:00:00Z and now + 5 minutes, is no more than 60 s before the pack's `signature.signed_at`, and does not go backwards within the session (60 s tolerance); an `UNLOCK_REQUEST` key is an achievement in the registered pack whose `supported_modes` include the event's mode. The daemon fills in the key, times and sequence numbers; your part is to send manifest achievement IDs and to support the modes you play in.
- `provenance.pack_id` and `pack_sha256` equal a pack registered on the platform for that `canonical_game_id`, and the platform's own Ed25519 verification of it (registered manifest, entry digests, platform keyring) is `VERIFIED_TRUSTED_KEY`.

Things that do **not** decide `TRUSTED`:

- `trust_tier` (`LOCAL` / `VERIFIED_INTEGRATION` / `COMPETITIVE`) in your config. It is an orthogonal dimension; it changes the event's `verification_state`, not its classification.
- `profiles.semantic.producer_ids`. The schema requires it and the daemon uses it: in a `VERIFIED_INTEGRATION` session an event from a listed producer is journaled `VERIFIED`, from an unlisted one `PENDING`. It is not part of the `TRUSTED` rule. A producer allowlist for trust was proposed (ADR-005) and shelved; whether to require it is an open owner question. List your exact `producer_id` anyway: reviewers check it.
- A launcher report or sidecar. They only identify the game.

### 2.3 Fair-play signals

The first fair-play violation in a session is recorded and makes every later unlock in that session `SELF_REPORTED` (a `VERIFIED_INTEGRATION` or `COMPETITIVE` session also drops to `LOCAL`). Progress is never deleted and the game is never stalled. You can see it in Game Health and `GET /health` (`sessions[].fair_play_violation`, `sessions[].trust_classification`).

What a game can send through `onehundo.h` 0.1.0:

| Situation | Call | Daemon records |
| :--- | :--- | :--- |
| Player restores a save state, rewinds, or loads any snapshot that is not the game's own save system | `onehundo_emit_lifecycle_signal(ctx, ONEHUNDO_SIGNAL_SAVE_STATE_LOAD, 0)` | `save_state_load` |
| Plane A: frames skipped because no slot was free | `onehundo_emit_lifecycle_signal(ctx, ONEHUNDO_SIGNAL_FRAME_GAP, n)` or `frame_gap_count` in the slot header | `excessive_frame_gap` once the session's gaps reach the daemon's limit (default 10) |
| Soft or hard reset | `ONEHUNDO_SIGNAL_SOFT_RESET` / `ONEHUNDO_SIGNAL_HARD_RESET` | no violation; Plane A hit counts reset |

Normal in-game saving and loading through the game's own save system is not a violation; do not signal it.

The daemon's violation list also has `cheat_toggle`, `memory_poke` and `debug_console_override`, but `onehundo.h` 0.1.0 has no call for them. Until it does, a port with cheats, a debug menu, noclip, a memory editor or similar must **stop sending stat, state and unlock events for the rest of the session** once any of them is used (or never connect when they are on at start-up), and say so in its submission. Reviewers check it.

### 2.4 Self-reported first, Verified later

Earliest unlock times are kept per label and never mixed: `earliest_trusted_at` and `earliest_self_reported_at` on the platform (`AchievementProgressionEntry` in [`openapi.yaml`](../../schemas/sync/openapi.yaml)), `trusted_unlocked_at` beside `unlocked_at` in the daemon's launcher API. A player can import an old save through Plane C (`SELF_REPORTED`, with its own date) and later earn the same achievement live. The first `TRUSTED` unlock of an achievement held only as self-reported returns `upgraded_to_trusted: true` and is celebrated like a first unlock; the earlier self-reported date stays on record.

### 2.5 How Verified compares to other sources

Verified unlocks are built on the same principles as RetroAchievements Hardcore: evaluated live while the game runs, rules fixed in a reviewed and signed definition, save states and cheats excluded. They are not equal to it on onehundo.org. The Open Achievement Protocol's trust order is RetroAchievements Hardcore > RetroAchievements Softcore > platform-verified > `onehundo_trusted` (Verified) > `rhdc` > `self_reported`; Verified unlocks count for events and playlists and can reach Completed, but not Mastered. The reason is in ADR-003: the daemon runs on the player's machine, so `TRUSTED` proves the pack's publisher and the evidence path, not that the player left the daemon unmodified. Attested builds are the later `COMPETITIVE` lane.

---

## 3. Pack authoring and local testing

### 3.1 Minimal pack layout

A `.onehundo` file is a ZIP archive (stored or deflate):

```text
my-port.onehundo
├── manifest.json               required; manifest.schema.json
├── achievements/default.json   Plane B rules: profiles.semantic.rules_file
├── rules/save.json             optional Plane C save rules: profiles.observation.rules_file (save-rules.schema.json)
├── rules/memory.json           optional Plane A rules: profiles.memory.rules_file ({"memory_rules": [...]})
└── assets/…                    optional icons (png/jpg/webp), referenced by icon_path
```

Allowed file types are `.json`, `.png`, `.jpg`, `.jpeg`, `.webp`, `.wasm`, `.sig` and `.md`; anything else, a symlink, a duplicate name, a `..` or absolute path, or a compression ratio over 100:1 fails validation. Icons must be your own artwork: never ship game assets.

Start from [`reference/examples/port_quickstart_pack/`](../../reference/examples/port_quickstart_pack/). The manifest fields a port needs:

| Field | Rule |
| :--- | :--- |
| `manifest_version` | `"0.1.0"` |
| `pack_id` | `^[a-z0-9][a-z0-9._-]{2,127}$`; name the runtime here (`publisher.game.port`) |
| `pack_version` | semver; bump it for every change you submit |
| `canonical_game_id` | `^[a-z0-9][a-z0-9._-]{1,127}$`; the same value your `onehundo_init` sends. Proposed by you, confirmed by OneHundo maintainers. |
| `title` | the clean game title, no `(PC Port)` or runtime suffix |
| `matchers` | at least one: `recomp_game_id`, `executable` (exact binary name), `build_id`, `sidecar_uuid`, … |
| `profiles.semantic` | `enabled: true`, `producer_ids` (1–32, your exact `producer_id`s), optional `declared_stats`, `rules_file` |
| `achievements[]` | `canonical_achievement_id`, `title`, `description`, `points` (0–1000), `supported_modes`, `minimum_trust_tier`; optional `hidden`, `icon_path` |

Rules file (`achievements/default.json`):

```json
{
  "rules": [
    { "achievement_id": "first_steps",    "event": "STATE_OBSERVE", "key": "area", "value": "town" },
    { "achievement_id": "pocket_money",   "event": "STAT_SET", "stat": "coins", "op": ">=", "threshold": 10 },
    { "achievement_id": "monster_hunter", "event": "STAT_INC", "stat": "enemies_defeated", "op": ">=", "threshold": 3 },
    { "achievement_id": "boss_down",      "event": "UNLOCK_REQUEST" }
  ]
}
```

An `UNLOCK_REQUEST` rule with a `key` is an alias for a retired ID that old builds still send (`{"achievement_id": "a35", "event": "UNLOCK_REQUEST", "key": "d01"}`). New code should send the manifest ID.

### 3.2 Validate

```bash
cargo build --manifest-path tools/onehundo-validate/Cargo.toml
VALIDATE=tools/onehundo-validate/target/debug/onehundo-validate

(cd my-pack && zip -X -r ../my-port.onehundo manifest.json achievements)
$VALIDATE pack my-port.onehundo              # structure and safety
$VALIDATE pack --strict my-port.onehundo     # required before submission
$VALIDATE sidecar onehundo.sidecar.json
```

`pack` checks the archive (zip-slip, symlinks, duplicates, size and ratio, allowed extensions), the manifest against the schema, that every referenced `rules_file` and `icon_path` exists, and Plane C save rules. `pack --strict` also rejects:

- placeholder text in any achievement title or description: `provisional slot`, `pending oap`, `legacy id`, `placeholder`, or the words `todo` / `tbd`;
- two achievements with the same title (case-insensitive);
- an enabled `observation` profile with no `rules_file` watcher that is not a template and holds at least one rule (built-in importers exempt: `steam_api`, `psn_trophy`, `nintendo.oot.longshot.pc`);
- an enabled `memory` profile whose `rules_file` has no `memory_rules`.

### 3.3 Isolated SPECTATOR smoke test

This runs a throwaway `onehundod` next to (never instead of) the player's own: its own socket, lock, data, config and Game Health port, `--offline`, no notifications. Your real unlocks, journal and credentials are untouched, no account is needed, and an unsigned pack is fine. Linux, from this repository:

```bash
# 0. Get onehundod: build onehundo-client (`cargo build --bins` -> target/debug/onehundod),
#    or use the AppImage: `OneHundo-x86_64.AppImage start <onehundod args>` runs the same daemon.
ONEHUNDOD=../onehundo-client/target/debug/onehundod
T=$(mktemp -d)

# 1. Build the example and its pack.
cmake -B build -S . && cmake --build build --target port_quickstart
(cd reference/examples/port_quickstart_pack && zip -X -q -r "$T/example.onehundo" manifest.json achievements)
$VALIDATE pack --strict "$T/example.onehundo"

# 2. Start an isolated daemon.
"$ONEHUNDOD" --offline --no-notify --retroarch-addr none \
  --data-dir "$T/data" --config-dir "$T/config" \
  --socket "$T/onehundo.sock" --lock-file "$T/onehundod.lock" \
  --health-addr 127.0.0.1:19851 --pack "$T/example.onehundo" &
OH_PID=$!

# 3. SPECTATOR pass: every event acked, nothing recorded.
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart --spectator
#   connected=1 emitted=5 acked=5 dropped=0 pending=0
curl -s 'http://127.0.0.1:19851/v1/launchers/achievements?canonical_game_id=example.port_quickstart'
#   "unlocked_count": 0, "pack_verification": "UNSIGNED"

# 4. STANDARD pass in the same throwaway dir: the rules fire.
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart
curl -s 'http://127.0.0.1:19851/v1/launchers/achievements?canonical_game_id=example.port_quickstart'
#   "unlocked_count": 4, each achievement "unlocked": true, "trust_classification": "SELF_REPORTED"

# 5. Fair-play pass: the session records the violation.
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart --load-state
curl -s http://127.0.0.1:19851/health      # sessions[0].fair_play_violation == "save_state_load"

# 6. Fail-open: with no daemon the game still runs and exits 0.
kill $OH_PID; wait $OH_PID
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart
#   connected=0 emitted=5 acked=0 dropped=0 pending=5
rm -rf "$T"
```

For your own game, replace the example binary and pack with yours and pass `--pack` your archive. What to look for:

- `acked == emitted` in a SPECTATOR session: your events reach the daemon and are journaled.
- Every achievement you expect unlocks in a STANDARD session, and none unlocks early.
- `SELF_REPORTED` is correct here: the pack is unsigned. The same build becomes `TRUSTED` only with the OneHundo-signed pack ([§2.2](#22-the-rule-in-full)).
- Your save-state and cheat paths behave as in [§2.3](#23-fair-play-signals).

Without a pack, a `LOCAL` session's `UNLOCK_REQUEST` still records its key as a local unlock, which is enough for a first "is it connected" check; stats and states need a pack's rules.

---

## 4. Plane A for recomps that expose memory

If your recomp keeps a guest-coherent memory image, Plane A lets a pack watch memory instead of instrumenting game code: set `ingestion_plane = ONEHUNDO_PLANE_MEMORY_ARENA`, register regions with `onehundo_arena_register_region`, and each frame `onehundo_arena_acquire_slot` → copy → `onehundo_arena_publish_slot` (`FREE → WRITING → READY → READING → FREE`). When no slot is free, report the skipped frames with `ONEHUNDO_SIGNAL_FRAME_GAP`; silent drops are not allowed. The pack's `profiles.memory` names the regions and a `rules_file` with `memory_rules`. Details: [`instructions/client-and-ipc.md`](../../instructions/client-and-ipc.md) §3 and the [overview](overview.md).

---

## Next

- [Submit your pack for review and signing](pack-submission.md).
- Shipping through a launcher or build tool? [Launcher Integration Guide](launchers.md).
- Questions: [onehundo-protocol Discussions](https://github.com/OneHundoOrg/onehundo-protocol/discussions).
