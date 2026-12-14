# Launcher Integration Guide

For launchers, frontends and build tools that **start** games but do not instrument them (decomp/recomp managers, mod managers, emulator frontends, store clients). The game itself still reports progress through Plane A, B or C. The launcher only tells the local daemon (`onehundod`) which game is running, and can show the player's achievements in its own UI.

Everything here is optional and vendor-neutral. A launcher that does nothing still works: the daemon also finds games by scanning running processes.

Instrumenting the game itself (a port, decomp or recomp)? See the [Ports, Decomps & Recomps Guide](ports-and-recomps.md). Publishing a pack for a game your launcher starts? See [Pack Submission & Signing](pack-submission.md).

---

## Local-first, no account

- `onehundod` evaluates `.onehundo` packs **entirely on the player's machine**. No login, account or network connection is needed to unlock or list achievements.
- Every endpoint below is served on **loopback only** (`127.0.0.1:19850`). Nothing a launcher sends leaves the machine.
- The daemon sends data to the cloud only after the player signs in to sync. `onehundod --offline` blocks every outbound request, even when a platform URL or credentials are on disk. There is no telemetry.
- Launcher reports and sidecars only **identify** a game. They never make an unlock `TRUSTED`; trust comes only from live runtime evidence and signed packs ([the full rule](ports-and-recomps.md#22-the-rule-in-full)).

## Calling rules

- **Fire and forget.** Use a short timeout (≤ 500 ms), run off the UI thread, ignore every error. If the daemon is not running, launch the game anyway.
- **Call from a back-end process.** The API refuses requests whose `Host` is not loopback and any browser request whose `Origin` is not the daemon's own (DNS-rebinding and CSRF protection). Plain HTTP clients (Python, Node `fetch` in the main process, Rust, curl) send no `Origin` and are fine. An Electron or webview renderer must call through its main process.
- JSON bodies and responses, UTF-8. Both `/v1/launchers/...` and `/launchers/...` paths are accepted.
- **Pass the environment through, and don't sandbox the socket away.** A game instrumented with `onehundo.h` finds the daemon through `ONEHUNDO_SOCKET` or `$XDG_RUNTIME_DIR` (Linux). If your launcher filters environment variables or runs games in a sandbox or container, keep `ONEHUNDO_*` variables and the daemon socket reachable, or the game's unlocks are silently lost ([fail-open](ports-and-recomps.md#13-fail-open-and-resilience-guarantees)).

---

## `POST /v1/launchers/report`

Tell the daemon a game started (`active: true`, the default) or stopped (`active: false`). Send it again whenever you like; repeat reports are cheap and do not notify the player twice.

```json
{
  "launcher": "decomp-buddy",
  "recomp_game_id": "banjorecomp",
  "canonical_game_id": "rare.banjo_kazooie",
  "app_id": null,
  "executable": "BanjoRecompiled",
  "install_dir": "/home/player/Games/BanjoRecomp",
  "save_dir": "/home/player/.local/share/BanjoRecomp/saves",
  "os": "linux",
  "active": true
}
```

| Field | Required | Meaning |
| :--- | :--- | :--- |
| `launcher` | yes | Short lowercase name of your launcher (`decomp-buddy`, `quiver`, `steam`). Packs may scope matchers to it. |
| `recomp_game_id` | no | Port/recomp identifier, see the [table below](#canonical-recomp_game_id-values). Strongest hint you can give. |
| `canonical_game_id` | no | OneHundo game ID (`rare.banjo_kazooie`), if you know it. |
| `app_id` | no | Store app ID (Steam `213610`). |
| `executable` | no | Game binary name or path. |
| `install_dir` | no | Echoed back in status. |
| `save_dir` | no | Existing directory is added to the daemon's watched folders for this game. |
| `os` | no | `linux`, `windows`, `macos`. |
| `active` | no | `true` (default) when running, `false` when it exits. |

At least one of `recomp_game_id`, `canonical_game_id`, `app_id`, `executable` or `save_dir` must identify a game. Response `200`:

```json
{ "game": { "launcher": "decomp-buddy", "canonical_game_id": "rare.banjo_kazooie",
            "pack_id": "rare.banjo_kazooie.recomp", "game_title": "Banjo-Kazooie",
            "active": true, "last_seen_at": "2026-12-06T12:00:00Z",
            "unlocked_count": 1, "total_achievements": 2, "completion_percent": 50, "...": "..." } }
```

`400` with `{"error": "..."}` when nothing identifies a game.

## `GET /v1/launchers/status`

What launchers have reported. Optional filters: `canonical_game_id`, `app_id`, `executable`.

```json
{ "games": [ { "launcher": "decomp-buddy", "canonical_game_id": "rare.banjo_kazooie", "active": true, "...": "..." } ],
  "retroarch": { "...": "..." } }
```

## `GET /v1/launchers/achievements`

Read-only list for an in-launcher achievement overlay: the matching pack's achievements merged with the player's local unlock state. Query with any of `canonical_game_id`, `recomp_game_id`, `app_id`, `executable` (and optionally `launcher`).

```text
GET http://127.0.0.1:19850/v1/launchers/achievements?recomp_game_id=banjorecomp
```

```json
{
  "pack_id": "rare.banjo_kazooie.recomp",
  "pack_version": "1.0.0",
  "canonical_game_id": "rare.banjo_kazooie",
  "title": "Banjo-Kazooie",
  "matched_by": "RecompGameId",
  "pack_verification": "VERIFIED_TRUSTED_KEY",
  "unlocked_count": 1,
  "total_achievements": 2,
  "points_earned": 10,
  "achievements": [
    {
      "canonical_achievement_id": "ach_mumbo_mountain",
      "title": "…", "description": "…", "points": 10, "hidden": false,
      "unlocked": true,
      "unlocked_at": "2026-12-01T10:00:00Z",
      "trusted_unlocked_at": null,
      "trust_classification": "SELF_REPORTED",
      "progression_mode": "STANDARD"
    },
    {
      "canonical_achievement_id": "ach_gruntilda",
      "title": "…", "description": "…", "points": 25, "hidden": false,
      "unlocked": false, "unlocked_at": null, "trusted_unlocked_at": null,
      "trust_classification": null, "progression_mode": null
    }
  ]
}
```

- `unlocked_at` is the earliest unlock in a counted mode; `SPECTATOR` never counts.
- `trust_classification` is `TRUSTED` once any unlock was trusted (`trusted_unlocked_at` is then its earliest time), else `SELF_REPORTED`; `null` while locked. Show the two differently, and do not hide self-reported unlocks.
- `hidden: true` achievements: show them as hidden until unlocked; never drop them from the list.
- `pack_verification`: `VERIFIED_TRUSTED_KEY` | `VERIFIED_UNKNOWN_KEY` | `UNSIGNED` | `INVALID_SIGNATURE`.
- `400` when no query parameter is given; `404` when no installed pack matches.

---

## `onehundo.sidecar.json`

Drop this file beside the game binary (or in the folder the game is started from) and the daemon recognises the game however it is launched: from your launcher, a desktop shortcut or a terminal. Build tools can write it at build time.

```json
{
  "schema_version": 1,
  "launcher": "decomp-buddy",
  "recomp_game_id": "banjorecomp",
  "canonical_game_id": "rare.banjo_kazooie",
  "executable": "BanjoRecompiled",
  "save_dir": "saves"
}
```

Contract: [`schemas/pack/sidecar.schema.json`](../../schemas/pack/sidecar.schema.json) (JSON Schema 2020-12). Check a file with `onehundo-validate sidecar onehundo.sidecar.json`. The daemon accepts exactly what the schema accepts; [conformance fixtures](../../conformance/fixtures/sidecar/) show both sides.

| Field | Required | Meaning |
| :--- | :--- | :--- |
| `schema_version` | yes | The integer `1` (not `"1"` or `1.0`). |
| `recomp_game_id` | one of these two | Port/recomp identifier, 1–128 characters, as in the report. |
| `canonical_game_id` | one of these two | OneHundo game ID matching `^[a-z0-9][a-z0-9._-]{1,127}$`. |
| `launcher` | no | 1–64 characters. Scopes pack matchers, as in the report. |
| `executable` | no, except via `cwd` | 1–256 characters. Exact binary name (case-insensitive, no wildcards; a path counts by its last segment). If set, only that binary is treated as the game. |
| `save_dir` | no | 1–256 characters, no NUL bytes, no `..` segments (`/` or `\` separated). Relative paths resolve against the sidecar's folder; absolute paths are kept. |

No other fields are allowed.

Rules:

- **Size:** a file over 64 KiB (65,536 bytes) is ignored.
- **All or nothing:** if any field breaks the schema (unknown field, wrong type, bad length or pattern, `..` in `save_dir`, no game identifier), the whole file is ignored.
- **Where it is found:** beside the running executable first, then in the process's working directory (`cwd`). A sidecar found only through `cwd` **must** name `executable`, and it applies only to the process whose binary name equals it exactly. That way a tool that just happens to start in the game folder is never taken for the game.
- `save_dir` is watched once it holds save or observation files the game's pack recognises, like any other discovered folder.
- Process scanning is Linux-only today. On other systems, use `POST /v1/launchers/report`.

---

## Canonical `recomp_game_id` values

Values the bundled packs match (case-insensitive). Each installed pack's `recomp_game_id` matchers are authoritative. If your port is missing, report `canonical_game_id`, or write and [submit a pack](pack-submission.md).

| `recomp_game_id` | Game (`canonical_game_id`) | Pack |
| :--- | :--- | :--- |
| `zelda64recomp`, `2ship2harkinian` | Majora's Mask (`nintendo.majoras_mask`) | `nintendo.mm.recomp` |
| `ship_of_harkinian`, `project_relink`, `triforce`, `rekarina`, `fritchii`, `lichii` | Ocarina of Time (`nintendo.oot.switch2`) | `nintendo.oot.forks` |
| `longshot` | Ocarina of Time, Longshot (`nintendo.oot.longshot.pc`) | `nintendo.oot.longshot.pc` |
| `sm64ex`, `render96`, `sm64coopdx` | Super Mario 64 (`nintendo.super_mario_64`) | `nintendo.sm64.recomp` |
| `starship` | Star Fox 64 (`nintendo.star_fox_64`) | `nintendo.starfox64.starship` |
| `banjorecomp` | Banjo-Kazooie (`rare.banjo_kazooie`) | `rare.banjo_kazooie.recomp` |
| `dk64_decomp` | Donkey Kong 64 (`rare.donkey_kong_64`) | `rare.dk64.starter` |
| `opengoal_jak1` | Jak and Daxter (`opengoal.jak_and_daxter`) | `opengoal.jak1.starter` |
| `opengoal_jak2` | Jak II (`opengoal.jak_2`) | `opengoal.jak2.starter` |
| `opengoal_jak3` | Jak 3 (`opengoal.jak_3`) | `opengoal.jak3.starter` |
| `unleashed_recomp` | Sonic Unleashed (`sega.sonic_unleashed`) | `sega.sonic_unleashed.recomp` |
| `bbport` | Bloodborne (`sony.bloodborne`) | `sony.bloodborne.bbport.pc` |
| `SPRJ0005`, `supermedo`, `sacredfire` | Bloodborne (`sony.bloodborne`) | `sony.bloodborne.forks` |

---

## Copy-paste snippets

Each one reports the game in the background and never blocks or fails the launch.

### Python (standard library)

```python
import json, threading, urllib.request

def onehundo_report(payload: dict) -> None:
    def send():
        try:
            req = urllib.request.Request(
                "http://127.0.0.1:19850/v1/launchers/report",
                data=json.dumps(payload).encode(),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            urllib.request.urlopen(req, timeout=0.5).close()
        except Exception:
            pass  # daemon not running: launch anyway
    threading.Thread(target=send, daemon=True).start()

onehundo_report({"launcher": "my-launcher", "recomp_game_id": "banjorecomp", "active": True})
```

### TypeScript (Node 18+, main process)

```ts
export function onehundoReport(payload: Record<string, unknown>): void {
  fetch("http://127.0.0.1:19850/v1/launchers/report", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload),
    signal: AbortSignal.timeout(500),
  }).catch(() => {}); // daemon not running: launch anyway
}

onehundoReport({ launcher: "my-launcher", recomp_game_id: "banjorecomp", active: true });
```

### Rust (`std` only)

```rust
use std::io::Write;
use std::net::{SocketAddr, TcpStream};
use std::time::Duration;

/// `json` is the report body, e.g. `{"launcher":"my-launcher","recomp_game_id":"banjorecomp"}`.
pub fn onehundo_report(json: String) {
    std::thread::spawn(move || {
        let addr = SocketAddr::from(([127, 0, 0, 1], 19850));
        let Ok(mut s) = TcpStream::connect_timeout(&addr, Duration::from_millis(250)) else {
            return; // daemon not running: launch anyway
        };
        let _ = s.set_write_timeout(Some(Duration::from_millis(250)));
        let _ = write!(
            s,
            "POST /v1/launchers/report HTTP/1.1\r\nHost: 127.0.0.1:19850\r\n\
             Content-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
            json.len(),
            json
        );
    });
}
```

Send the same body with `"active": false` when the game exits.
