# Security & Threat Model

This document outlines the security assumptions, trust boundaries, and mitigation strategies across the `onehundo-protocol` surface.

---

## 1. Threat Boundaries

```text
┌────────────────────────────────────────────────────────┐
│                      UNTRUSTED ZONE                    │
│   • Untrusted Pack Files (.onehundo)                   │
│   • Malicious Game Code or Modified Runtimes           │
│   • External Save Files (Plane C)                      │
└────────────────────────────────────────────────────────┘
                           │
       Validator Checks &  │  IPC Protocol Boundaries
       Sandbox Enforcement │
                           ▼
┌────────────────────────────────────────────────────────┐
│                   LOCAL TRUSTED ZONE                   │
│   • onehundo-client Daemon (onehundod)                 │
│   • Local SQLite State Journal                         │
└────────────────────────────────────────────────────────┘
                           │
       TLS 1.3 / OpenAPI   │  Ed25519 Signatures
       Device Auth Tokens  │
                           ▼
┌────────────────────────────────────────────────────────┐
│                   CLOUD PLATFORM ZONE                  │
│   • onehundo-platform Verification Engines             │
│   • Canonical Catalogue and Global Rankings            │
└────────────────────────────────────────────────────────┘
```

---

## 2. Pack Archive Security Constraints

Pack archives (`.onehundo`) are distributed over public networks and may be created by community members. The conformance validator enforces:

1. **Zip-Slip Directory Traversal:**
   - Any entry path containing parent directory markers (`..`), relative prefixes (`./`), or absolute prefixes (`/` or `C:\`) is strictly rejected.
2. **Symbolic Links & Hard Links:**
   - Archives containing Unix symbolic links or directory symlinks are rejected.
3. **Decompression Bombs (Zip Bombs):**
   - The ratio of uncompressed size to compressed size is strictly bounded to a maximum of `100:1`.
   - Single-entry maximum uncompressed size is capped at 64 MiB; total archive uncompressed size is capped at 256 MiB.
4. **File Whitelisting:**
   - Only approved extensions (`.json`, `.png`, `.jpg`, `.webp`, `.wasm`, `.sig`, `.md`) are permitted inside packs. Executables (`.exe`, `.so`, `.dll`, `.bat`, `.sh`) are rejected.
5. **Publisher Signatures (authenticity):**
   - An optional Ed25519 `signature` covers the manifest and the SHA-256 of every other archive file (RFC 8785 JCS, domain prefix `onehundo:pack:v1\0`; `instructions/packs-and-achievements.md` §4). Clients verify strictly and report `VERIFIED_TRUSTED_KEY`, `VERIFIED_UNKNOWN_KEY`, `UNSIGNED` or `INVALID_SIGNATURE`. Signatures prove integrity and publisher; they never relax the archive checks above or raise an event's trust tier.

---

## 3. Shared Memory Isolation (Plane A)

1. Memory descriptors explicitly declare the maximum memory buffer length.
2. The daemon maps memory strictly read-only wherever supported by host OS memory protections.
3. Lock-free slot handoffs use bounded ring sizes, preventing unbounded buffer growth.
4. Sequence overflows or state corruption trigger automatic slot invalidation and a `FRAME_GAP` log.
