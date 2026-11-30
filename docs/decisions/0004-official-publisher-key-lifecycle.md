# ADR-004: Official Publisher Key Lifecycle

- **Status:** Accepted
- **Date:** 2026-11-29
- **Deciders:** OneHundo owner (Phase 4, step 3)

## Decision

1. The official OneHundo publisher key is an Ed25519 signing key used only for pack releases. Mint it offline on a controlled, access-logged system. Keep the private key in offline hardware-backed custody or an equivalent managed signing device; it must never be committed to git, copied to a build host, or placed in a web/server environment variable. Online services receive only signed archives and public key material.
2. Assign every public key a globally unique `key_id`. A `key_id` is never reused, including after retirement or compromise. Rotation creates a new key and `key_id`; publish the new public key to protocol, client, and platform keyrings before signing with it. Keep the old key trusted during a bounded overlap so existing releases remain verifiable, then retire it from active signing.
3. On suspected compromise, stop signing immediately, revoke the key in every maintained keyring, publish the revocation and affected pack versions, and issue replacement packs under a new key. Revocation takes precedence over historical verification: consumers must not continue to classify a revoked key as trusted. Retirement without compromise may retain historical verification policy, but the key cannot sign new releases.
4. A signature covers the manifest and SHA-256 digest of every archive entry except `manifest.json`, using the ADR-002 input. Registration stores that exact digest map as `onehundo_packs.entry_digests` and the SHA-256 of the complete archive. Verify the archive digest and every entry digest before registration; the platform independently verifies the signature from the registered manifest, digest map, and current keyring. Never register a signature without both digest layers.
5. Signing and registration tools accept a private key path supplied by the operator, never print or persist private key bytes, and produce a reviewable registration record containing pack id/version, archive SHA-256, entry digests, manifest, key id, and public-key fingerprint.

## Consequences

- ADR-002's wire format is unchanged. Key lifecycle and revocation policy are now explicit.
- This decision did not mint a key. The owner later provisioned `onehundo-official-2026-12`; its public key is published in the maintained keyrings and its private seed remains outside source control. Custody exception: it was generated on the local development/build PC in `~/onehundo-offline-keys`, rather than the offline hardware-backed custody specified above. The owner moved `onehundo-official-2026-12.seed.b64` to encrypted offline USB storage. Deleting it from that directory left two unencrypted copies in the workstation's desktop Trash (`~/.local/share/Trash/`); on 2026-11-30 the owner reported verifying them against the USB seed (public key `288fd3d6…410e2a`) and permanently deleting them, and a filename check of its home directory and data drive found no copy left. Deletion on a copy-on-write filesystem and SSD is not proof of erasure. The exception and original generation location remain part of the key's custody history.
- Keyring updates must be coordinated across protocol, client, and platform. A compromised key cannot be made safe by merely rotating the signing tool.
