# ADR-006: Pack Index and Pack Updates Without a Client Release

- **Status:** Accepted (ADR-005 is the shelved producer allowlist, kept only in `archive/adr-005-producer-allowlist`)
- **Date:** 2026-12-06
- **Deciders:** OneHundo owner (asked 2026-12-06 that packs update without a client release, and that only trusted-key packs install)

## Context

The daemon reads packs from its data directory. Until now the only way a new or edited pack reached a player was a client release that bundles it. `GET /v1/packs/resolve` answers one matcher at a time and needs a bearer, and a daemon cannot match a game it holds no pack for.

## Decision

1. `GET /v1/packs/index` lists every public pack (platform lifecycle `confirmed`, never `revoked`) once, at its newest public version, ordered by `pack_id`, as `PackResolveResponse` items. It is public (no bearer), short-cached, and answers `304` to a matching `If-None-Match`. Additive: `0.1.0` consumers are unaffected.
2. A daemon may install a pack from the index only when all of these hold, else it keeps what it has:
   * `download_url` is `https` on the configured platform host or its `cdn.` subdomain (a loopback `http` platform in tests may serve its own origin);
   * the archive is fetched without redirects, is at most 16 MiB, and passes the same archive safety checks as any pack (zip-slip, symlinks, duplicates, size/ratio);
   * its SHA-256 equals `pack_sha256`, and its manifest names the entry's `pack_id` and `pack_version`;
   * it loads under this client's manifest rules (a pack using a newer format than the client knows is skipped, not partly read);
   * it verifies as `VERIFIED_TRUSTED_KEY` under the client's own keyring (ADR-002/004). The index's `signature_key_id` is a hint only, never trust.
3. It installs with the bundled-pack rule: written atomically into the data directory's `packs/`, only when newer than (or as new as and more trusted than) the held copy, keeping the replaced file as `.bak`; never replacing a newer pack, never touching `--pack` or a `--data-dir` someone else manages. The running registry is reloaded; no restart.
4. Only a daemon on the default data directory checks (the desktop app always; `onehundod` unless `--data-dir` names another), a minute after start and then every 6 hours, with no account needed. `--offline` makes no index request. A failed check is logged and remembered by SHA-256 for the run, so a bad archive is not downloaded again and again.

## Consequences

- Each new or edited pack still needs the owner's offline signature before players receive it; the platform can no longer ship a pack the client would not trust.
- A pack format change still needs a client release; older clients skip such packs and keep their copy.
- The platform must serve the index from the same public set as `/v1/packs/resolve` (`isPublicPack`).
