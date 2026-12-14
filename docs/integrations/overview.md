# Runtime Integration Overview

This guide explains how developers of emulators, recompilations, source ports, and tools integrate with `onehundo-protocol`.

## Adoption kit

| You are… | Start here |
| :--- | :--- |
| A native port, decomp or recomp developer | [Ports, Decomps & Recomps Guide](ports-and-recomps.md): fail-open quickstart, Verified (`TRUSTED`) rules, pack authoring, isolated smoke test |
| Ready to publish a pack | [Pack Submission & Signing](pack-submission.md): lifecycle, checklist, review, OneHundo-only signing |
| A launcher, frontend or build tool | [Launcher Integration Guide](launchers.md): loopback API, `onehundo.sidecar.json` |

---

## Choosing Your Ingestion Plane

| Scenario | Plane | Primary Mechanisms |
| :--- | :--- | :--- |
| Console emulators (e.g. Ares, DuckStation, PCSX2, RPCS3) | **Plane A** | `onehundo_arena_*` APIs, shared memory ring buffer, frame lifecycle signals. |
| Static recompilations (e.g. N64/PS1/PS2 static recomp) | **Plane A or B** | Plane A if coherent memory layout exposed; Plane B if events instrumented directly. |
| Native source ports & decompilations (e.g. `bbport`) | **Plane B** | `onehundo_stat_set()`, `onehundo_stat_inc()`, `onehundo_unlock_request()`. |
| Unmodified PC games & external save scanners | **Plane C** | File save scanners emitting observation records to `onehundod`. |

Launchers and build tools that start games (and do not instrument them) report the running game to the daemon over loopback HTTP, or drop an `onehundo.sidecar.json` beside the build. See the [Launcher Integration Guide](launchers.md).

---

## Plane B Quickstart (Native Source Ports / Decompilations)

The quickstart, its fail-open guarantees and a compilable example ([`reference/examples/port_quickstart.c`](../../reference/examples/port_quickstart.c)) are in the [Ports, Decomps & Recomps Guide](ports-and-recomps.md#1-quickstart). In short: fill an `onehundo_client_config_t` (`canonical_game_id`, `producer_id`, a fresh UUID `session_id` per launch), call `onehundo_init` once, then `onehundo_stat_set` / `onehundo_stat_inc` / `onehundo_state_observe` / `onehundo_unlock_request` from gameplay code and `onehundo_shutdown` at exit. Calls never block and succeed with no daemon running; use one context from one thread at a time.
