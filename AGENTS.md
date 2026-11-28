# Agent instructions: `onehundo-protocol`

The OneHundo guidance lives in the workspace root, one level above this repository:

- [`../AGENTS.md`](../AGENTS.md): engineering, security and contract rules for all three repos
- [`../DESIGN.md`](../DESIGN.md): design system and provenance/trust display
- [`../PLAN.md`](../PLAN.md): verified current state and roadmap

If you only have this repository, these rules are the minimum:

- This repo owns the contracts: `include/onehundo/onehundo.h` (strict ISO C99; `<stdint.h>`, `<stddef.h>`, `<stdbool.h>` only; `struct_size` + `api_version` guards; API `0.1.0`), `schemas/` (JSON Schema 2020-12, OpenAPI 3.1), `reference/c/` transports, `conformance/`, `tools/onehundo-validate/`.
- Changes are backward-compatible and additive unless the owner approves otherwise. Change contracts here first, then update `onehundo-client` and `onehundo-platform` in the same session.
- Never collapse `progression_mode`, `trust_tier`, `evidence_class` and `verification_state`; keep `receipt_status` separate from `acceptance_status`; daemons ack only after a durable commit.
- No daemon loops, SQLite, `rcheevos`, UI code, ROMs, dumps or copyrighted assets here. Pack `title`s are clean canonical game titles; runtimes go in `pack_id`, matchers and `producer_ids`.
- Deep dives: `instructions/client-and-ipc.md` (socket path precedence, `HELLO`, IPC), `instructions/packs-and-achievements.md`, `instructions/server-and-ecosystem.md`, `docs/decisions/`.

## Verify

```bash
gcc -x c -std=c99 -Wall -Wextra -Werror -pedantic include/onehundo/onehundo.h -fsyntax-only
g++ -x c++ -Wall -Wextra -Werror -pedantic include/onehundo/onehundo.h -fsyntax-only
cmake -B build -S . && cmake --build build && ctest --test-dir build --output-on-failure
cargo test  --manifest-path tools/onehundo-validate/Cargo.toml
cargo clippy --manifest-path tools/onehundo-validate/Cargo.toml --all-targets -- -D warnings
python3 conformance/tests/run_conformance.py
```
