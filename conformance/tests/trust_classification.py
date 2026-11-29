"""
Reference derivation of `trust_classification` (instructions/server-and-ecosystem.md section 4).

Each case in conformance/fixtures/trust/classification-cases.json has the event fields, the daemon's
provenance, the session's fair-play state and what the platform found; `expected` holds the daemon's
and the platform's value.
"""

from typing import Any, Dict

LIVE_EVIDENCE = {"DIRECT_INTEGRATION_EVENT", "RUNTIME_OBSERVED"}
TRUSTED = "TRUSTED"
SELF_REPORTED = "SELF_REPORTED"


def _live(case: Dict[str, Any], provenance: Dict[str, Any]) -> bool:
    return (
        provenance.get("source_kind") == "LIVE_RUNTIME"
        and case["event_kind"] != "OBSERVATION_IMPORT"
        and case["evidence_class"] in LIVE_EVIDENCE
        and case["verification_state"] != "REJECTED"
    )


def daemon_classification(case: Dict[str, Any]) -> str:
    provenance = case.get("provenance") or {}
    trusted = (
        _live(case, provenance)
        and provenance.get("pack_verification") == "VERIFIED_TRUSTED_KEY"
        and case.get("session_fair_play_clean") is True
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
    )
    return TRUSTED if trusted else SELF_REPORTED
