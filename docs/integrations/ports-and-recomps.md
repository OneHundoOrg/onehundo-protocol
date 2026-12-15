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

**Vendoring without CMake.** If your build has its own compiler driver (a Rust build script, Meson, a builder that globs every `.c` in one folder), copy exactly these files and keep this layout:

```text
your-src/onehundo/                 any folder name; this is the one you vendor into
├── onehundo/onehundo.h            from include/onehundo/: must stay in an onehundo/ subfolder
├── onehundo_internal.h            from reference/c/ (private; includes "onehundo/onehundo.h")
├── onehundo_json_fmt.h            from reference/c/ (private)
├── onehundo_uuid.h                from reference/c/ (private)
├── transport_posix.c              from reference/c/
└── transport_win32.c              from reference/c/ (only if you build for Windows)
```

The layout matters because `onehundo_internal.h` includes `"onehundo/onehundo.h"` and the transports include the three private headers by bare name, all relative to the including file, so no `-I` flag is needed. A builder that compiles every `.c` in a folder but does not descend into subfolders can compile one small file of yours beside the vendored folder instead of the transport itself:

```c
/* onehundo_sdk.c: the only OneHundo translation unit */
#ifdef _WIN32
#include "onehundo/transport_win32.c"
#else
#include "onehundo/transport_posix.c"
#endif
```

Keep the MIT and Apache-2.0 license texts beside the vendored files, and note the protocol commit you copied from.

### 1.2 Integrate (fail-open)

```c
#include <onehundo/onehundo.h>

static onehundo_context_t *g_oh;

void oh_init(void) {
    onehundo_client_config_t cfg;
    onehundo_client_config_init(&cfg);                        /* LOCAL tier, STANDARD mode, Plane B */
    cfg.canonical_game_id = "example.port_quickstart";        /* your pack's canonical_game_id */
    cfg.producer_id       = "port_quickstart_pc";             /* listed in the pack's producer_ids */
    cfg.session_id        = NULL;                             /* SDK makes a fresh UUID v4 (§1.4) */
    cfg.ingestion_plane   = ONEHUNDO_PLANE_SEMANTIC_EVENT;    /* the default, shown for clarity */
    cfg.progression_mode  = ONEHUNDO_PROGRESSION_MODE_STANDARD; /* or ..._SPECTATOR for test runs */
    if (onehundo_init(&g_oh, &cfg, sizeof(cfg)) != ONEHUNDO_OK) g_oh = NULL;
}

/* Anywhere in gameplay code; never check the result. */
if (g_oh) onehundo_state_observe(g_oh, "area", "town");
if (g_oh) onehundo_stat_set(g_oh, "coins", 12);
if (g_oh) onehundo_stat_inc(g_oh, "enemies_defeated", 1);
if (g_oh) onehundo_unlock_request(g_oh, "boss_down");

/* When the player turns on a cheat, debug menu, noclip or memory editor (§2.3). */
if (g_oh) onehundo_emit_lifecycle_signal(g_oh, ONEHUNDO_SIGNAL_CHEAT_TOGGLE, 0);

/* At exit. */
if (g_oh) { onehundo_shutdown(g_oh); g_oh = NULL; }
```

The complete, compilable version (with save-state and cheat hooks and a SPECTATOR switch) is [`reference/examples/port_quickstart.c`](../../reference/examples/port_quickstart.c), built by CMake as `port_quickstart` and checked with `-std=c99 -pedantic -Wall -Wextra -Werror`. Its pack is [`reference/examples/port_quickstart_pack/`](../../reference/examples/port_quickstart_pack/).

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
- **Keep-alive for games that send rarely.** A port that only sends unlocks may call the SDK once an hour, and until then a daemon that started after the game (or restarted) has not seen `HELLO`, and acks sit unread. `onehundo_get_diagnostics` also reconnects, flushes the ring and reads acks, so call it from your main loop a few times a second (or every few hundred frames); it is non-blocking like every other call.
- **RFC 8259 escaping.** Every string you pass is escaped (`"`, `\`, control characters 0x00–0x1F) before it goes on the wire. A string too long for its buffer (event `key` over 255 escaped bytes, `state_observe` value over 1,023) returns `ONEHUNDO_ERR_BUFFER_TOO_SMALL` and nothing is sent.
- **Commit before ack.** The daemon writes each event to its SQLite journal before it sends `EVENT_ACK`; `events_acked` counts those acks.
- **One thread per context.** Calls are non-blocking, not thread-safe: use a context from one thread at a time (or one context per thread).
- **No network, no account.** The SDK only reaches the local daemon. The daemon evaluates packs and records unlocks with no login; `onehundod --offline` blocks every outbound request even when credentials are on disk.

Fail-open also means a broken connection is silent. Two common causes:

- **Sandboxes.** A process sandbox that hides or remaps `$XDG_RUNTIME_DIR`, or denies `connect()` on Unix sockets (Landlock or seccomp rules, Flatpak, a container, a game's own opt-in sandbox), blocks `onehundo.sock`. The game runs normally, sends nothing, and the player sees no error. Allow the socket path (see [`instructions/client-and-ipc.md`](../../instructions/client-and-ipc.md) for the lookup order) or document that the sandbox disables achievements.
- **Launchers and environment filtering.** `ONEHUNDO_SOCKET` (and any switch of your own, such as a SPECTATOR flag) must reach the game process. If the game must be started by a launcher, builder or wrapper rather than as `./game`, set the variables in that launcher's environment, and check whether it filters variables (allow-lists, env files that keep only known names).

Log `is_connected` from `onehundo_get_diagnostics` once, a second or so after start, and the counters once at exit (`connected=… emitted=… acked=… dropped=… pending=…`). One line is enough to tell "no daemon" from "events never sent" when a player reports missing unlocks.

### 1.4 Session IDs: one fresh UUID per launch

Every `onehundo_init` needs a session ID no earlier run used. The daemon deduplicates on `(producer_id, session_id, sequence_number)` and the SDK restarts `sequence_number` at 1 on every init, so reusing a session ID makes the daemon drop the new run's events as duplicates.

Leave `cfg.session_id` `NULL` (or empty) and the reference transports make a fresh random RFC 4122 version 4 UUID for that init: `getrandom` or `/dev/urandom` on POSIX, `RtlGenRandom` on Windows. If the system generator fails, they fall back to mixing the clock, the process ID, the context address and a per-process counter, which still differs between runs but is not cryptographically random. The stub transport always uses that fallback.

You can still pass your own: set `cfg.session_id` to a new UUID v4 from your engine every launch (36 characters, `8-4-4-4-12` hex) if you want to log or show the same ID. Never hard-code one.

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

For a Plane B session the sidecar is a convenience, not a requirement: when no stronger matcher fits, the daemon falls back to the `canonical_game_id` your `HELLO` sends. A pack whose `build_id` matcher names an official release therefore still judges a build made from source, as long as `canonical_game_id` matches.

### 1.6 Don't unlock on save load

Most ports find achievements by watching game state (flags, inventory, counters) and sending `onehundo_unlock_request` when a condition becomes true. The trap is loading a save: every flag in it appears at once, and a naive diff sends every achievement the save already holds as a live event. If that session is clean and the pack is signed, they are all recorded `TRUSTED`, which is exactly what Verified must not mean (a copied or old save proves nothing; [§2.1](#21-why-the-plane-matters)).

Send only transitions the player caused during play:

1. **Take a baseline on load.** When the game loads a save (or creates a new one), read your conditions once and store the result as the baseline. Send nothing for that read.
2. **Drop the baseline whenever state is replaced in bulk:** back to the title screen, a save reload or slot switch, a "retry from last save" or death reload, a new game. The next good read after that becomes the new baseline. If your hook into the save system can miss a case, add guards: a condition that goes true → false (state went back, so another save was loaded), or many conditions turning true in the same poll, means "re-baseline", not "unlock".
3. **Emit only live false → true transitions against the baseline,** and each achievement at most once per session. Let state settle for a few polls after loading screens before trusting a read.

Achievements a save already holds are Plane C's job: a pack's `observation` profile imports them from the save file as `SELF_REPORTED`, with the save's own dates ([§2.4](#24-self-reported-first-verified-later)). When the player later earns one live, it is upgraded to Verified.

Test this before anything else: load a save that holds achievements and check that `events_emitted` stays 0 (see [§3.3](#33-isolated-spectator-smoke-test)).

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
5. **Named producer (Plane B only, [ADR-005](../decisions/0005-semantic-producer-allowlist.md)):** the signed pack has `profiles.semantic.enabled: true` and lists your exact `producer_id` in `profiles.semantic.producer_ids`. An event from an unlisted producer, or judged by a pack whose semantic profile is off, is `SELF_REPORTED` however clean the session. The event's `provenance.ingestion_plane` says which plane it came from (`SEMANTIC_EVENT` or `MEMORY_ARENA`; missing means `SEMANTIC_EVENT`); Plane A events (`MEMORY_ARENA`) skip this rule. In a `VERIFIED_INTEGRATION` session the list also decides `verification_state`: `VERIFIED` for a listed producer, `PENDING` for an unlisted one.

**On onehundo.org** (§4.3) the daemon's label is only a claim. The platform re-derives it and never upgrades `SELF_REPORTED`. It requires rules 1, 2 (by its own check), 4 and 5 (against the registered pack's manifest), plus:

- the event is `ACCEPTED`: its `idempotency_key` equals `<producer_id>:<session_id>:<sequence_number>`; `occurred_at` lies between 2024-01-01T00:00:00Z and now + 5 minutes, is no more than 60 s before the pack's `signature.signed_at`, and does not go backwards within the session (60 s tolerance); an `UNLOCK_REQUEST` key is an achievement in the registered pack whose `supported_modes` include the event's mode. The daemon fills in the key, times and sequence numbers; your part is to send manifest achievement IDs and to support the modes you play in.
- `provenance.pack_id` and `pack_sha256` equal a pack registered on the platform for that `canonical_game_id`, and the platform's own Ed25519 verification of it (registered manifest, entry digests, platform keyring) is `VERIFIED_TRUSTED_KEY`.

Things that do **not** decide `TRUSTED`:

- `trust_tier` (`LOCAL` / `VERIFIED_INTEGRATION` / `COMPETITIVE`) in your config. It is an orthogonal dimension; it changes the event's `verification_state`, not its classification.
- A launcher report or sidecar. They only identify the game.

### 2.3 Fair-play signals

The first fair-play violation in a session is recorded and makes every later unlock in that session `SELF_REPORTED` (a `VERIFIED_INTEGRATION` or `COMPETITIVE` session also drops to `LOCAL`). Progress is never deleted and the game is never stalled. You can see it in Game Health and `GET /health` (`sessions[].fair_play_violation`, `sessions[].trust_classification`).

What a game can send through `onehundo.h` 0.1.0:

| Situation | Call | Daemon records |
| :--- | :--- | :--- |
| Player restores a save state, rewinds, or loads any snapshot that is not the game's own save system | `onehundo_emit_lifecycle_signal(ctx, ONEHUNDO_SIGNAL_SAVE_STATE_LOAD, 0)` | `save_state_load` |
| Plane A: frames skipped because no slot was free | `onehundo_emit_lifecycle_signal(ctx, ONEHUNDO_SIGNAL_FRAME_GAP, n)` or `frame_gap_count` in the slot header | `excessive_frame_gap` once the session's gaps reach the daemon's limit (default 10) |
| Player turns on a cheat, a debug menu or console, noclip, a memory editor or similar | `onehundo_emit_lifecycle_signal(ctx, ONEHUNDO_SIGNAL_CHEAT_TOGGLE, 0)`, once, when it is first used (or right after `onehundo_init` if it is on at start-up) | `cheat_toggle` |
| Programmatic automation: a control bridge or remote-control API, input injection, input replay or recording playback, TAS tools, scripted runs, debug commands such as teleport or warp | `ONEHUNDO_SIGNAL_CHEAT_TOGGLE`, right after `onehundo_init` if the session starts with it enabled, else when it is first used. Pad input sent through a bridge counts too. | `cheat_toggle` |
| The build itself alters gameplay: code or data patches applied at build time (ExeFS/IPS patches, gameplay mods compiled in), as opposed to cosmetic or performance changes | `ONEHUNDO_SIGNAL_CHEAT_TOGGLE` right after `onehundo_init`, every session of that build. If you can't tell a patch's effect, treat it as gameplay-altering. | `cheat_toggle` |
| Soft or hard reset | `ONEHUNDO_SIGNAL_SOFT_RESET` / `ONEHUNDO_SIGNAL_HARD_RESET` | no violation; Plane A hit counts reset |

Normal in-game saving and loading through the game's own save system is not a violation; do not signal it.

`ONEHUNDO_SIGNAL_CHEAT_TOGGLE` (value 6) is new in the reference transports of this repository; `ONEHUNDO_API_VERSION` stays 0.1.0 because the change is additive. On the wire the transports send `{"signal":6,"frame_gap_count":0,"cheat_toggle":true}`, so a daemon that predates the value still records `cheat_toggle` from the field. An older copy of the transports rejects value 6 with `ONEHUNDO_ERR_INVALID_ARGUMENT`, which is harmless in fail-open code but records nothing: build against the current transports. Signal every cheat-like feature your build has, and say in your submission which ones you signal.

There is no separate automation value: report automation and build-time patches with `ONEHUNDO_SIGNAL_CHEAT_TOGGLE`, and log the reason on your side if you want to tell them apart.

One consequence: **a TRUSTED unlock can't be checked end to end by CI or a scripted test.** A test harness that drives your game is automation, so its sessions are correctly `SELF_REPORTED`. Automated tests show that events arrive and fair-play signals fire; the first `TRUSTED` result has to come from a person playing by hand against the OneHundo-signed pack (what to read: [§3.3](#33-isolated-spectator-smoke-test)).

Sending the signal is enough: you may keep sending events, and they are recorded as `SELF_REPORTED`. You may also stop sending stat, state and unlock events for the rest of the session instead, or as well; that is your choice. The daemon's violation list also names `memory_poke` and `debug_console_override`, but nothing sets them today; a game reports all of these cases with `ONEHUNDO_SIGNAL_CHEAT_TOGGLE`.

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

> **It still reads real saves.** "Isolated" covers what the daemon writes, not what it reads. If a pack it loads has an enabled `observation` profile whose `watch_paths` point at the player's real save folder (most real game packs do), the throwaway daemon scans those saves at start and imports their achievements as `SELF_REPORTED` (the log says `initial scan: N imported`). Your first live unlock may then already show as unlocked. To keep the test clean, run it as a user or `$HOME` with no saves for the game, or judge results per session in `event_journal` rather than by `unlocked_count` (checklist below).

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

# 5. Run it again: a new session, nothing dropped as a duplicate.
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart
curl -s http://127.0.0.1:19851/health
#   "plane_b_events_committed": 15 (5 per run), and three sessions[] with different session_id values

# 6. Fair-play passes: each new session records its violation and is SELF_REPORTED.
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart --load-state
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart --cheat
curl -s http://127.0.0.1:19851/health
#   one new session with "fair_play_violation": "save_state_load", one with "cheat_toggle"

# 7. Fail-open: with no daemon the game still runs and exits 0.
kill $OH_PID; wait $OH_PID
ONEHUNDO_SOCKET="$T/onehundo.sock" ./build/port_quickstart
#   connected=0 emitted=5 acked=0 dropped=0 pending=5
rm -rf "$T"
```

For your own game, replace the example binary and pack with yours and pass `--pack` your archive. If a launcher or builder must start your game, launch it that way with `ONEHUNDO_SOCKET` in the launcher's environment ([§1.3](#13-fail-open-and-resilience-guarantees)). What to look for:

- `acked == emitted` in a SPECTATOR session: your events reach the daemon and are journaled.
- Every run opens a session with a new `session_id`, and `plane_b_events_committed` rises by everything each run sent ([§1.4](#14-session-ids-one-fresh-uuid-per-launch)).
- Every achievement you expect unlocks in a STANDARD session, and none unlocks early.
- Loading a save that already holds achievements sends nothing: `emitted=0` for that session ([§1.6](#16-dont-unlock-on-save-load)).
- `SELF_REPORTED` is correct here: the pack is unsigned. The same build becomes `TRUSTED` only with the OneHundo-signed pack that lists your `producer_id` ([§2.2](#22-the-rule-in-full)); `GET /health` shows `sessions[].semantic_producer_allowed` so you can check the listing.
- Your save-state and cheat paths behave as in [§2.3](#23-fair-play-signals). Lifecycle signals are not journal rows: check fair play in `GET /health` (`sessions[].fair_play_violation`, `sessions[].trust_classification`), not in `event_journal`.

Reading results per event. The journal is `onehundo_state.db` in the daemon's `--data-dir`:

```bash
sqlite3 "$T/data/onehundo_state.db" \
  "SELECT session_id, sequence_number, key, trust_classification, verification_state,
          json_extract(provenance_json, '$.pack_verification')
   FROM event_journal ORDER BY id"
```

- **`verification_state` = `UNVERIFIED` beside `TRUSTED` is normal.** At the default `LOCAL` tier events are `UNVERIFIED`; `verification_state` and `trust_classification` are separate dimensions ([§2.2](#22-the-rule-in-full), "Things that do not decide `TRUSTED`"). Read `trust_classification`.
- **`unlocked_count` does not show upgrades.** If the achievement was already held as `SELF_REPORTED` (a Plane C import, see the note above), a live `TRUSTED` unlock leaves `unlocked_count` unchanged and sets `trusted_unlocked_at` on that achievement in `/v1/launchers/achievements` ([§2.4](#24-self-reported-first-verified-later)). Check `trust_classification` and `trusted_unlocked_at`, not the count.
- **The pack is found without a sidecar or matching build ID.** When no other matcher fits (for example a `build_id` naming an official release, which a source build never has), the daemon matches the pack by the `canonical_game_id` in your `HELLO` ([§1.5](#15-let-the-daemon-find-your-build-onehundosidecarjson)).

To see `TRUSTED` end to end, load the OneHundo-signed pack instead of yours and play by hand: no harness, bridge or replay ([§2.3](#23-fair-play-signals)). The unlock's row should read `TRUSTED` with `pack_verification` `VERIFIED_TRUSTED_KEY`.

Without a pack, a `LOCAL` session's `UNLOCK_REQUEST` still records its key as a local unlock, which is enough for a first "is it connected" check; stats and states need a pack's rules.

---

## 4. Plane A for recomps that expose memory

If your recomp keeps a guest-coherent memory image, Plane A lets a pack watch memory instead of instrumenting game code: set `ingestion_plane = ONEHUNDO_PLANE_MEMORY_ARENA`, register regions with `onehundo_arena_register_region`, and each frame `onehundo_arena_acquire_slot` → copy → `onehundo_arena_publish_slot` (`FREE → WRITING → READY → READING → FREE`). When no slot is free, report the skipped frames with `ONEHUNDO_SIGNAL_FRAME_GAP`; silent drops are not allowed. The pack's `profiles.memory` names the regions and a `rules_file` with `memory_rules`. Details: [`instructions/client-and-ipc.md`](../../instructions/client-and-ipc.md) §3 and the [overview](overview.md).

### 4.1 Runtime bridges: one integration for every game on a runtime

A shared runtime (an N64 or Xbox 360 recompilation runtime) can carry one bridge for all of its games ([ADR-007](../decisions/0007-shared-runtime-bridges-rom-hash.md)). The bridge does not know which game it runs or what memory its pack watches, so:

1. **Name the game by its image.**

   ```c
   cfg.canonical_game_id = NULL;             /* the pack is found by the ROM hash */
   cfg.rom_hash          = rom_sha256_hex;   /* lowercase SHA-256 of the game image the runtime verified */
   cfg.producer_id       = "n64modernruntime";
   cfg.ingestion_plane   = ONEHUNDO_PLANE_MEMORY_ARENA;
   ```

2. **Ask which memory to publish.** Call `onehundo_arena_get_requested_regions` from your frame loop (it also reads the daemon's acks). It returns 0 ranges until the daemon's `HELLO_ACK` arrives, and stays at 0 when no pack has that hash; publish nothing then. Register one region (`region_id` 0, offset 0) so the daemon maps the arena.
3. **Each frame, copy only those ranges.** Copy each range, in the guest's byte order (byte-swap if your runtime stores memory host-endian), to its `offset_in_payload` in one slot. Then publish. A few KiB a frame costs microseconds; whole-memory snapshots do not fit a slot.

Never match on the runtime's name. Report runtime mods that change gameplay, input automation, and cheat or debug features with `ONEHUNDO_SIGNAL_CHEAT_TOGGLE` (§2.3). Report frames you could not publish with `ONEHUNDO_SIGNAL_FRAME_GAP`.

---

## Next

- [Submit your pack for review and signing](pack-submission.md).
- Shipping through a launcher or build tool? [Launcher Integration Guide](launchers.md).
- Questions: [onehundo-protocol Discussions](https://github.com/OneHundoOrg/onehundo-protocol/discussions).
