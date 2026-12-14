# Pack Submission & Signing

How a pack written by a port, decomp or recomp developer (or a community author) becomes an official, signed OneHundo pack whose live unlocks can be **Verified** (`TRUSTED`). Read the [Ports, Decomps & Recomps Guide](ports-and-recomps.md) first; it covers the integration, the pack format and local testing.

The short version: **you build and test with an unsigned pack; OneHundo reviews it and signs it.** Signing is never done by submitters, and the signing key never leaves OneHundo's offline custody.

---

## 1. Lifecycle

| State | Who | What it means |
| :--- | :--- | :--- |
| **Local (unsigned)** | You | The pack loads in your own `onehundod` (`--pack`, or dropped in the data directory's `packs/`). `pack_verification` is `UNSIGNED`, so every unlock is `SELF_REPORTED`. Iterate freely here. |
| **`created`** | OneHundo | Your submission is registered on the platform. Not public. |
| **`validated`** | OneHundo | The registered archive passes `onehundo-validate pack --strict`, the achievement list is real and complete, and the triggers were checked in play. Still not public. |
| **`confirmed`** | OneHundo owner | Reviewed, signed with the official publisher key, and public: `/v1/packs/resolve`, `/v1/packs/index`, the catalog. Players' daemons install it automatically. |
| **`revoked`** | OneHundo | Withdrawn; final. A new version needs a new submission. |

Only `confirmed` packs are public. Sync is never gated: events from players running any pack still reach the platform, and the platform judges them against its registered packs.

Once a pack is `confirmed` and listed in `GET /v1/packs/index`, every daemon on the default data directory checks the index a minute after start and then every 6 hours, and installs a newer `VERIFIED_TRUSTED_KEY` pack without a client release ([ADR-006](../decisions/0006-pack-index-and-updates-without-client-release.md)). A pack that needs a newer pack format than a client understands is skipped by that client.

---

## 2. Before you submit

Your pack must pass:

```bash
onehundo-validate pack --strict your-pack.onehundo
# [OK] your-pack.onehundo: VALID pack archive, strict authenticity passed (N entries verified)
```

and your build must pass the [isolated smoke test](ports-and-recomps.md#33-isolated-spectator-smoke-test): every event acked in a SPECTATOR session, every achievement unlocking at the right moment in a STANDARD session, nothing sent when a save that already holds achievements is loaded ([guide §1.6](ports-and-recomps.md#16-dont-unlock-on-save-load)), your save-state path recording `save_state_load`, and your cheat path recording `cheat_toggle`.

---

## 3. Submission checklist

Open a thread in [onehundo-protocol Discussions](https://github.com/OneHundoOrg/onehundo-protocol/discussions) with:

- [ ] **The archive:** the unsigned `.onehundo` file, with a new `pack_version` if it replaces an earlier one. No `signature` block.
- [ ] **`--strict` output:** the full `onehundo-validate pack --strict` line from the archive you attach.
- [ ] **Identity:**
  - `pack_id` (names your runtime, e.g. `publisher.game.port`);
  - proposed `canonical_game_id` (the value your `onehundo_init` sends; OneHundo maintainers confirm or assign it);
  - every `producer_id` your builds send, all listed in `profiles.semantic.producer_ids` (with `profiles.semantic.enabled: true`): an unlisted producer's events are never Verified ([ADR-005](../decisions/0005-semantic-producer-allowlist.md));
  - your `recomp_game_id` and exact executable names, as matchers and in your `onehundo.sidecar.json` (attach it; `onehundo-validate sidecar` must pass).
- [ ] **Source:** a link to the code that calls `onehundo.h` (commit or tag), so reviewers can see each event's trigger.
- [ ] **Event map:** for every achievement, the call that unlocks it (`onehundo_unlock_request` ID, or the stat/state rule and where the game sends it).
- [ ] **Fair-play coverage:**
  - where the build sends `ONEHUNDO_SIGNAL_SAVE_STATE_LOAD` (save states, rewind, snapshot restore), or "none: the build has no save states";
  - where the build sends `ONEHUNDO_SIGNAL_CHEAT_TOGGLE` for each cheat, debug menu or console, noclip, memory editor or similar feature, for programmatic automation (control bridges, input injection or replay, TAS tools) and for gameplay-altering build-time patches ([guide §2.3](ports-and-recomps.md#23-fair-play-signals)), and whether it also stops sending events after it, or "none: the build has no such features";
  - Plane A only: where `ONEHUNDO_SIGNAL_FRAME_GAP` is sent.
- [ ] **Session IDs:** each `onehundo_init` leaves `session_id` `NULL` (the SDK generates a fresh UUID v4) or passes a new UUID v4 of its own; never a fixed one ([guide §1.4](ports-and-recomps.md#14-session-ids-one-fresh-uuid-per-launch)).
- [ ] **List provenance:** where the achievement list comes from (the original game's list, or your own design) and that titles and descriptions are final text, not stand-ins.
- [ ] **Assets:** icons, if any, are your own artwork with a licence that allows OneHundo to redistribute them. No ROMs, dumps, game assets or keys anywhere in the archive.

---

## 4. Review

Reviewers check:

1. `--strict` passes on the exact archive you attached. Signing adds only the `signature` block to its `manifest.json` and binds every other file by SHA-256, so what is signed is what was reviewed.
2. The manifest: clean `title` (runtime names belong in `pack_id`, matchers and `producer_ids`), exact `executable` matchers (no broad globs), `supported_modes` and `minimum_trust_tier` that match how the game is played.
3. The triggers: each achievement fires at its described moment, not earlier, and only from live play. A rule that can be satisfied by loading a save is a Plane C rule, which is always `SELF_REPORTED`.
4. Fair-play coverage as listed above.
5. Nothing copyrighted in the archive.

Changes are requested in the thread. A pack that is fine but not yet checked in play can stay `validated` until it is.

---

## 5. Signing is internal

- Official packs are signed by OneHundo maintainers with the publisher key `onehundo-official-2026-12` (public key in [`keyring/trusted-keys.json`](../../keyring/trusted-keys.json)), under [ADR-004](../decisions/0004-official-publisher-key-lifecycle.md): the private key is kept offline, never in git, CI, a build host or a server environment. Signing happens after review, by hand, from that custody.
- The signature binds the manifest and the SHA-256 of every other file in the archive ([ADR-002](../decisions/0002-ed25519-pack-signatures.md); signing input in [`instructions/packs-and-achievements.md`](../../instructions/packs-and-achievements.md) §4). Changing any byte of any file after signing makes the pack `INVALID_SIGNATURE`, so every change, however small, is a new `pack_version` and a new review and signature.
- Do not sign the pack you submit. `tools/sign_pack.py` exists for OneHundo's own release process. A pack signed with your own key verifies as `VERIFIED_UNKNOWN_KEY`, which is `SELF_REPORTED`. A player can add a key to their own daemon's `trusted-keys.json`, but that changes only their local label: onehundo.org verifies against its own keyring and shows those unlocks as Self-reported.
- If a signing key is ever compromised, it is revoked in every keyring and affected packs are re-issued under a new key (ADR-004 §3).

---

## 6. After it is public

- Players with the desktop app receive the pack within hours, with no client update. Players can also install it by hand.
- Your build becomes Verified-capable with no code change: the same events, judged by the signed pack, are `TRUSTED` in clean live sessions from the `producer_id`s the pack lists ([guide §2.2](ports-and-recomps.md#22-the-rule-in-full)).
- Players who imported old saves keep those unlocks as Self-reported; the first live `TRUSTED` unlock upgrades the achievement ([guide §2.4](ports-and-recomps.md#24-self-reported-first-verified-later)).
- For a new achievement, a fixed trigger or a new `producer_id`: bump `pack_version` and submit again.
