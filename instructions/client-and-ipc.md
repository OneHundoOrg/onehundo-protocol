# Client & IPC Specification

This document defines the wire contracts, memory ordering semantics, and handshake lifecycle for the OneHundo client daemon (`onehundod`) and game runtimes.

---

## 1. IPC Architecture

Communication between game runtimes (emulators, source ports) and the local daemon (`onehundod`) operates across two channels:
1. **Control / Event Channel:** Bi-directional messaging for lifecycle, registration, semantic events, and acknowledgements.
   - POSIX: Unix Domain Socket (`$ONEHUNDO_SOCKET` override, then `$XDG_RUNTIME_DIR/onehundo.sock`, falling back to `/tmp/onehundo.sock`)
   - Windows: Named Pipe (`\\.\pipe\onehundo`)
2. **Memory Arena Channel (Plane A only):** Shared memory ring buffer for zero-copy state handoff.
   - POSIX: POSIX shared memory (`shm_open`)
   - Windows: Named Shared Memory (`CreateFileMappingW`)

---

## 2. Framing & Message Structure

All control/event messages are framed with a standard 24-byte, 64-bit aligned binary header, followed by payload (structured binary or UTF-8 JSON):

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Magic (0x31303048 = '100H')                |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          Version (1)          |         Message Type          |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                             Flags                             |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                         Payload Length                        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |
+                   Sequence Number (64-bit)                    +
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                        Payload Data...                        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

### Message Types

| ID | Name | Direction | Description |
| :--- | :--- | :--- | :--- |
| `0x0001` | `HELLO` | Runtime -> Daemon | Handshake initiating session with client info, `ingestion_plane`, `progression_mode`, and `trust_tier`; optional `rom_hash` (hex digest of the game image). With `rom_hash`, `canonical_game_id` may be empty and the daemon resolves the pack by `rom_hash` alone (ADR-007). |
| `0x0002` | `HELLO_ACK` | Daemon -> Runtime | Handshake acknowledgement with daemon session ID and capabilities. For a Plane A session whose pack has a memory profile: `memory_regions`, the guest ranges to publish and their offsets in each snapshot payload (ADR-007; read with `onehundo_arena_get_requested_regions`). |
| `0x0003` | `ARENA_REGISTER` | Runtime -> Daemon | Plane A: registers memory regions and shared memory token. |
| `0x0004` | `ARENA_ACK` | Daemon -> Runtime | Confirms shared memory mapping. |
| `0x0010` | `EVENT_PUBLISH` | Runtime -> Daemon | Plane B: semantic event (`STAT_SET`, `STAT_INC`, `UNLOCK_REQUEST`). |
| `0x0011` | `EVENT_ACK` | Daemon -> Runtime | Confirms durable disk commit of the event (Commit-Before-Ack). |
| `0x0020` | `LIFECYCLE_SIGNAL` | Runtime -> Daemon | Frame tick, save state load, reset, gap, or cheat toggle signal (§5). |
| `0x00FF` | `GOODBYE` | Runtime <-> Daemon | Clean session termination. |

---

## 3. Plane A Shared Memory Slot Protocol

For zero-copy guest memory snapshotting, the shared memory segment is organized into a ring of snapshot slots. Each slot is guarded by an atomic state variable:

```text
+-------------------------------------------------------+
|                 Slot Ownership Lifecycle              |
+-------------------------------------------------------+
|                                                       |
|        +----------+                  +----------+     |
|        |          |  Producer writes |          |     |
|   +--->|   FREE   |----------------->| WRITING  |     |
|   |    |          |                  |          |     |
|   |    +----------+                  +----------+     |
|   |                                        |          |
|   | Consumer                               | Release  |
|   | completes                              v          |
|   |    +----------+  Acquire         +----------+     |
|   |    |          |<-----------------|          |     |
|   +----| READING  |                  |  READY   |     |
|        |          |                  |          |     |
|        +----------+                  +----------+     |
|                                                       |
+-------------------------------------------------------+
```

### Slot States:
1. `ONEHUNDO_SLOT_FREE (0)`: Slot available for the producer (game runtime / emulator).
2. `ONEHUNDO_SLOT_WRITING (1)`: Producer is copying guest memory into the slot buffer.
3. `ONEHUNDO_SLOT_READY (2)`: Producer has finalized the write (memory fence released).
4. `ONEHUNDO_SLOT_READING (3)`: Consumer (client daemon) is evaluating memory in the slot.

If no slots are in state `FREE` when the emulator advances a frame, the runtime must emit `ONEHUNDO_SIGNAL_FRAME_GAP` with the count of skipped frames. Silent frame drops are prohibited.

---

## 4. Plane B Commit-Before-Ack Protocol

For semantic events:
1. Game runtime emits `EVENT_PUBLISH` containing:
   - `producer_id` (UUID or unique string)
   - `session_id` (UUID; a new one for every session. When `onehundo_client_config_t.session_id` is `NULL` or empty, the reference transports generate a lowercase RFC 4122 v4 UUID from the OS CSPRNG: `getrandom` / `/dev/urandom` on POSIX, `RtlGenRandom` on Windows; `reference/c/onehundo_uuid.h`. If the generator fails they mix the clock, process ID, context address and a per-process counter instead: still different per run, not cryptographically random; the stub transport always does this. Reusing a session ID across runs makes the daemon drop the new run's events as duplicates, because sequence numbers restart at 1.)
   - `sequence_number` (strictly monotonic integer starting at 1)
   - Idempotency key: `producer_id + session_id + sequence_number`
2. Daemon receives event, validates schema, and writes it to the local SQLite WAL journal with an fsync flush.
3. Daemon emits `EVENT_ACK` with `sequence_number`.
4. If runtime loses connection before receiving `EVENT_ACK`, it retransmits upon reconnection using the same sequence number.

---

## 5. Lifecycle Signals & Fair Play

`onehundo_emit_lifecycle_signal(ctx, signal, frame_gap_count)` sends `LIFECYCLE_SIGNAL` with a JSON payload `{"signal": <ONEHUNDO_SIGNAL_* value>, "frame_gap_count": <n>}`. Plane A runtimes may also set `lifecycle_signal` in a snapshot slot header.

| Value | Signal | Meaning | Fair-play violation |
| :--- | :--- | :--- | :--- |
| 1 | `NORMAL_FRAME` | Normal frame step | no |
| 2 | `SAVE_STATE_LOAD` | Save state, rewind or snapshot restored (not the game's own save system) | yes: `save_state_load` |
| 3 | `SOFT_RESET` | Warm reset | no |
| 4 | `HARD_RESET` | Power cycle | no |
| 5 | `FRAME_GAP` | `frame_gap_count` frames skipped (no `FREE` slot) | yes once the session's gaps reach the daemon's limit: `excessive_frame_gap` |
| 6 | `CHEAT_TOGGLE` | A cheat, debug menu or console, noclip, memory editor or similar was turned on | yes: `cheat_toggle` |

The first fair-play violation is recorded on the session and makes every later unlock in it `SELF_REPORTED` (`server-and-ecosystem.md` §4.2 rule 4); a `VERIFIED_INTEGRATION` or `COMPETITIVE` session also drops to `LOCAL`. Progress is never deleted and the game is never stalled. Runtimes send `CHEAT_TOGGLE` once, when the first such tool is used.

`CHEAT_TOGGLE` was added after `0.1.0` was frozen, additively. The reference transports send it as `{"signal":6,"frame_gap_count":0,"cheat_toggle":true}`: a daemon that does not know value 6 ignores the unknown `signal` but acts on `"cheat_toggle": true`, which daemons already accepted. A runtime built against an older reference transport gets `ONEHUNDO_ERR_INVALID_ARGUMENT` for value 6 and must treat it like any other failed call (fail open).
