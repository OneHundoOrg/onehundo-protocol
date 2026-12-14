# onehundo-protocol

[![Specification Version](https://img.shields.io/badge/spec-v0.1.0--provisional-blue.svg)](versions/v0.1.0/)
[![License: MIT OR Apache-2.0](https://img.shields.io/badge/License-MIT%20OR%20Apache--2.0-blue.svg)](LICENSE-MIT)
[![Standards: ISO C99](https://img.shields.io/badge/standard-ISO%20C99-brightgreen.svg)](include/onehundo/onehundo.h)

**Authoritative protocol specification, wire/pack schemas, public C99 SDK, and conformance suite for the [OneHundo](https://onehundo.org) universal achievement ecosystem (`OneHundoOrg`).**

This repository is public under `MIT OR Apache-2.0`. Its [GitHub Discussions](https://github.com/OneHundoOrg/onehundo-protocol/discussions) are the public community hub; report client bugs in [onehundo-client Issues](https://github.com/OneHundoOrg/onehundo-client/issues). The hosted `onehundo-platform` repository is private and proprietary.

---

## Overview

`onehundo-protocol` ([`https://github.com/OneHundoOrg/onehundo-protocol`](https://github.com/OneHundoOrg/onehundo-protocol)) establishes a vendor-neutral, local-first achievement protocol designed to span emulators, static recompilations, native game source ports (e.g. `bbport`), and external observation of unmodified PC titles.

### Core Design Principles

1. **Standardise contracts, not assumptions:** We do not mandate how a game is written or emulated; we standardize how runtime state and semantic events are handed off, validated, and synchronized.
2. **Strict separation of concerns:**
   - **[`onehundo-protocol`](https://github.com/OneHundoOrg/onehundo-protocol)** *(this repository, Public, dual `MIT OR Apache-2.0`)*: Authoritative schemas, ABI headers (`onehundo.h`), reference transports, and conformance tests.
   - **[`onehundo-client`](https://github.com/OneHundoOrg/onehundo-client)** *(Public, dual `MIT OR Apache-2.0`)*: Local daemon (`onehundod`), append-only SQLite WAL journal, `rcheevos` evaluation, `Game Health` diagnostics, and desktop notifications.
   - **[`onehundo-platform`](https://github.com/OneHundoOrg/onehundo-platform)** *(Private, Proprietary)*: Global registry, identity, Open Achievement Protocol (OAP) catalog, pack registry/projection, `/v1/*` cloud sync, and web UI (`onehundo.org`).
3. **Commit-before-Ack:** The local client daemon commits critical game events to durable non-volatile storage before issuing an acknowledgement to the game runtime.
4. **Receipt vs. Acceptance:** Transport ingestion success (`RECEIVED` | `DUPLICATE`) is strictly separated from progression validation decisions (`ACCEPTED` | `PENDING_REVIEW` | `REJECTED`).
5. **Local-first, no account, no telemetry:** `onehundod` loads `.onehundo` packs and evaluates every achievement on the player's machine. Unlocks, stats and history live in a local SQLite journal and work with no login, no account and no network. The daemon sends nothing until the player signs in to sync. Run `onehundod --offline` to rule out every outbound request, even with a `platform_url` or credentials on disk. There are no analytics or usage pings. The one other request the client makes is the desktop app's update check, which fetches a public release file with no player data and can be turned off. Launchers integrate over loopback only (`127.0.0.1:19850`, see [Launcher Integration Guide](docs/integrations/launchers.md)).

---

## Integrate OneHundo (Adoption Kit)

Self-serve guides for external developers. No account, server or network is needed to integrate or test.

- **[Ports, Decomps & Recomps Guide](docs/integrations/ports-and-recomps.md):** a fail-open C99 quickstart ([`reference/examples/port_quickstart.c`](reference/examples/port_quickstart.c)), how Verified (`TRUSTED`) achievements work, pack authoring, and an isolated SPECTATOR smoke test against `onehundod --offline`.
- **[Pack Submission & Signing](docs/integrations/pack-submission.md):** from an unsigned local pack to a reviewed pack signed by OneHundo and published.
- **[Launcher Integration Guide](docs/integrations/launchers.md):** loopback API and `onehundo.sidecar.json` for launchers, frontends and build tools.
- **[Integration Overview](docs/integrations/overview.md):** choosing a plane (emulators, recomps, ports, unmodified games).

---

## The Three Ingestion Planes

```text
┌────────────────────────────────────────────────────────────────────────┐
│                        ONEHUNDO INGESTION PLANES                       │
├──────────────────────────┬─────────────────────────┬───────────────────┤
│ Plane A: Memory Arena    │ Plane B: Semantic Event │ Plane C: External │
│ (Emulators / Static Rec) │ (Native Ports / Source) │ (Save Importers)  │
├──────────────────────────┼─────────────────────────┼───────────────────┤
│ • Described guest memory │ • Typed gameplay facts  │ • Platform API    │
│ • Lock-free ring/slots   │ • Monotonic sequence    │ • Disk save scans │
│ • Explicit buffer state  │ • Idempotency key       │ • Evidence-only   │
│ • Frame lifecycle tags   │ • Commit-before-ack     │ • Non-live replay │
└──────────────────────────┴─────────────────────────┴───────────────────┘
```

- **Plane A — Memory Arena:** Designed for console emulators and static recompilations exposing contiguous or banked guest address spaces. Host applications describe memory regions (base, length, endianness, coherence) and exchange snapshot slot buffers following a strict state cycle (`FREE -> WRITING -> READY -> READING -> FREE`).
- **Plane B — Semantic Events:** Designed for native decompilations, source ports (such as `bbport`), and instrumented PC games. Runtimes emit structured facts (`STAT_SET`, `STAT_INC`, `STATE_OBSERVE`, `UNLOCK_REQUEST`) tagged with sequence numbers and idempotency keys.
- **Plane C — External Observation:** Designed for unmodified games. Imports filesystem save states, platform achievements, and external monitors. Stored strictly as **evidence**, never masquerading as live deterministic events.

---

## Four Orthogonal State Dimensions

Every event, state entry, and achievement record models these four orthogonal dimensions independently:

```text
┌──────────────────┐  ┌──────────────────┐  ┌──────────────────┐  ┌──────────────────┐
│ Progression Mode │  │    Trust Tier    │  │  Evidence Class  │  │Verification State│
├──────────────────┤  ├──────────────────┤  ├──────────────────┤  ├──────────────────┤
│ STANDARD         │  │ LOCAL            │  │ DIRECT_INTEGR... │  │ PENDING          │
│ ENCORE           │  │ VERIFIED_INTEG.. │  │ RUNTIME_OBSERVED │  │ VERIFIED         │
│ SPECTATOR        │  │ COMPETITIVE      │  │ PLATFORM_CONF... │  │ UNVERIFIED       │
│                  │  │                  │  │ LOCALLY_OBSERVED │  │ REJECTED         │
│                  │  │                  │  │ INFERRED         │  │                  │
└──────────────────┘  └──────────────────┘  └──────────────────┘  └──────────────────┘
```

---

## Repository Structure

```text
onehundo-protocol/
├── AGENTS.md                  # Autonomous agent workflow rules and contracts
├── README.md                  # This file
├── CONTRIBUTING.md            # Guidelines for issues, PRs, and schemas
├── docs/                      # Architectural specifications and ADRs
│   ├── architecture/          # In-depth architectural write-ups
│   ├── decisions/             # Architecture Decision Records (ADRs)
│   ├── security/              # Threat models and sandboxing guidelines
│   └── integrations/          # Adoption kit: overview, ports-and-recomps, pack-submission, launchers
├── instructions/              # Cross-repo contract instructions
│   ├── client-and-ipc.md      # Daemon wire protocol & IPC specifications
│   ├── packs-and-achievements.md # Pack archive structure & manifest schemas
│   └── server-and-ecosystem.md   # Cloud sync, device registration & APIs
├── include/
│   └── onehundo/
│       └── onehundo.h         # Strict ISO C99 public header
├── schemas/                   # Normative JSON Schema Draft 2020-12 & OpenAPI
│   ├── pack/                  # .onehundo manifest, save rules, trusted keys, onehundo.sidecar.json
│   ├── events/                # Semantic event schemas
│   ├── memory-arena/          # Memory region descriptors & snapshot headers
│   ├── external-observation/  # Observation record schemas
│   └── sync/                  # OpenAPI 3.1 cloud synchronization contract
├── reference/                 # Reference implementations and examples
│   ├── c/                     # Reference transports (Stub, POSIX, Win32)
│   └── examples/              # Integration examples (port_quickstart.c + pack, bbport)
├── tools/
│   └── onehundo-validate/     # Pack and fixture validation tool
├── conformance/
│   ├── fixtures/              # Synthetic test fixtures incl. sidecar/ (no copyrighted assets)
│   └── tests/                 # End-to-end conformance test suite
└── versions/
    └── v0.1.0/                # Tagged protocol artifacts for v0.1.0
```

---

## Current Status (Phases 0–3 & Stage 1 Verified · Remaining Phase 4 Next)

- **Phase 0 & Phase 1 (Complete):** Strict C99 header (`onehundo.h`), JSON Schema 2020-12 & OpenAPI 3.1 contracts, `onehundo-validate`, conformance fixtures, and Plane B end-to-end integration (`bbport` -> `onehundod` -> `onehundo-platform`).
- **Phase 1.5 (Complete):** POSIX/Win32 IPC transport updates (`$ONEHUNDO_SOCKET` / `$XDG_RUNTIME_DIR/onehundo.sock` discovery before `/tmp/onehundo.sock`, buffered `EVENT_ACK`s, `HELLO` `progression_mode`/`trust_tier`), ThreadSanitizer-clean atomic `slot_state` reads in `reference/c/transport_stub.c`, and Rust Clippy-clean `onehundo-validate`.
- **Phase 2 & Phase 3 (Complete):** `v0.1.0` contracts remained frozen while `onehundo-client` and `onehundo-platform` verified Plane A shared-memory ring `rcheevos` cross-runtime portability and Plane C external observation (`Goldberg`, `RPCS3`/`shadPS4`, Longshot `progress.sav`, Game Health & Pack Browser UI, desktop notifications, and `Self-reported` OAP projection).
- **Phase 4 Stage 1 (Complete):** Added `schemas/pack/save-rules.schema.json` (declarative binary/JSON/INI/KV save watchers and `template` placeholder safety) and additive `manifest.schema.json` / `openapi.yaml` Stage 1 extensions (`executable`, `app_id`, `save_path_glob`, `steamos`/`android`/`ios`, optional `os`/`launcher` query params on `GET /v1/packs/resolve`) while preserving full `v0.1.0` backward compatibility.
- **Launcher drop-in kit (2026-12-06):** `schemas/pack/sidecar.schema.json` formalises `onehundo.sidecar.json` (checked by `onehundo-validate sidecar` and `conformance/fixtures/sidecar/`). `onehundod` (client) finds sidecars beside running game binaries on Linux and watches their `save_dir`. Its loopback API adds `recomp_game_id` to `POST /v1/launchers/report` and a read-only `GET /v1/launchers/achievements`. `onehundod --offline` guarantees no outbound requests. See the [Launcher Integration Guide](docs/integrations/launchers.md).
- **Phase 4 Remaining (Next):** Community `.onehundo` pack authoring, Ed25519 signature verification, async rarity workers, the `COMPETITIVE` trust lane, and additional save watchers (including future shared-runtime parsers).

The client currently ships a Linux x86_64 AppImage. Protocol reference transports include POSIX and Win32 implementations, but their presence does not mean the OneHundo client ships Windows or macOS builds; cross-platform client transport and packaging remain future work.

---

## Getting Started

### Building Reference SDK & Validator

Requirements:
- C99-compliant compiler (`gcc` or `clang`)
- Rust toolchain (`cargo` >= 1.70)
- CMake >= 3.16

```bash
# Build reference SDK and run C/C++ + POSIX IPC conformance tests
cmake -B build -S .
cmake --build build
ctest --test-dir build --output-on-failure

# Build, test, and lint conformance validator
cargo test --manifest-path tools/onehundo-validate/Cargo.toml
cargo clippy --manifest-path tools/onehundo-validate/Cargo.toml --all-targets -- -D warnings

# Run cross-fixture conformance script
python3 conformance/tests/run_conformance.py
```

### Validating Pack Archives & Sidecars

```bash
cargo run --manifest-path tools/onehundo-validate/Cargo.toml -- \
  pack path/to/sample.onehundo
cargo run --manifest-path tools/onehundo-validate/Cargo.toml -- \
  pack --strict path/to/shipped.onehundo
cargo run --manifest-path tools/onehundo-validate/Cargo.toml -- \
  sidecar path/to/onehundo.sidecar.json
```

`pack --strict` is for packs you ship to players. It also rejects:
- achievement titles or descriptions with placeholder text (`provisional slot`, `pending oap`, `legacy id`, `placeholder`, `todo`, `tbd`)
- duplicate achievement titles
- an enabled `observation` profile with no `rules_file` watcher that is not a template and holds at least one rule. Built-in native importers are exempt: `steam_api` and `psn_trophy` sources, and `nintendo.oot.longshot.pc`.
- an enabled `memory` profile whose `rules_file` has no `memory_rules`

Plain `pack` checks structure and safety only, so synthetic conformance fixtures still pass.

---

## License

Licensed under either of:
- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))
- MIT license ([LICENSE-MIT](LICENSE-MIT))

at your option.
