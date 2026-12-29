"""
Reference derivation of `trust_classification` (instructions/server-and-ecosystem.md section 4).

Each case in conformance/fixtures/trust/classification-cases.json has the event fields, the daemon's
provenance, the session's fair-play state, the matched pack's `profiles.semantic` (`pack_semantic`,
null when it has none; a registered pack that matches is the same archive), `profiles.memory`
(`pack_memory`, null when it has none) and what the platform found; `expected` holds the daemon's
and the platform's value. `session_lifecycle_signals`, when present, lists the lifecycle signals the
session sent before the event: `SAVE_STATE_LOAD` and `CHEAT_TOGGLE` are fair-play violations
(instructions/client-and-ipc.md section 5).
"""

from typing import Any, Dict

LIVE_EVIDENCE = {"DIRECT_INTEGRATION_EVENT", "RUNTIME_OBSERVED"}
FAIR_PLAY_SIGNALS = {"SAVE_STATE_LOAD", "CHEAT_TOGGLE"}
TRUSTED = "TRUSTED"
SELF_REPORTED = "SELF_REPORTED"


def _live(case: Dict[str, Any], provenance: Dict[str, Any]) -> bool:
    return (
        provenance.get("source_kind") == "LIVE_RUNTIME"
        and case["event_kind"] != "OBSERVATION_IMPORT"
        and case["evidence_class"] in LIVE_EVIDENCE
        and case["verification_state"] != "REJECTED"
    )


def _session_clean(case: Dict[str, Any]) -> bool:
    signals = set(case.get("session_lifecycle_signals", []))
    return case.get("session_fair_play_clean") is True and not (signals & FAIR_PLAY_SIGNALS)


def _plane_allowed(case: Dict[str, Any], provenance: Dict[str, Any]) -> bool:
    """ADR-005 (amended 2026-12-29): a Plane B event counts only from a producer the pack enables
    and lists; provenance without `ingestion_plane` (daemons before ADR-005) counts as
    SEMANTIC_EVENT. A Plane A event counts only when the pack enables `profiles.memory`."""
    plane = provenance.get("ingestion_plane", "SEMANTIC_EVENT")
    if plane == "MEMORY_ARENA":
        memory = case.get("pack_memory") or {}
        return memory.get("enabled") is True
    if plane != "SEMANTIC_EVENT":
        return False
    semantic = case.get("pack_semantic") or {}
    return semantic.get("enabled") is True and case.get("producer_id") in semantic.get("producer_ids", [])


def daemon_classification(case: Dict[str, Any]) -> str:
    provenance = case.get("provenance") or {}
    trusted = (
        _live(case, provenance)
        and provenance.get("pack_verification") == "VERIFIED_TRUSTED_KEY"
        and _session_clean(case)
        and _plane_allowed(case, provenance)
    )
    return TRUSTED if trusted else SELF_REPORTED


def platform_classification(case: Dict[str, Any]) -> str:
    provenance = case.get("provenance") or {}
    seen = case["platform"]
    claimed = seen.get("claimed", daemon_classification(case))
    trusted = (
        claimed == TRUSTED
        and _live(case, provenance)
        and seen["acceptance_status"] == "ACCEPTED"
        and seen["registered_pack_matches"] is True
        and seen["pack_verification"] == "VERIFIED_TRUSTED_KEY"
        and _plane_allowed(case, provenance)
    )
    return TRUSTED if trusted else SELF_REPORTED
