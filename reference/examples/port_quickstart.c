/**
 * @file port_quickstart.c
 * @brief Minimal fail-open Plane B integration for a decomp, recomp or native PC port.
 *
 * Pairs with reference/examples/port_quickstart_pack/ and the smoke test in
 * docs/integrations/ports-and-recomps.md. Strict ISO C99: builds with
 *   -std=c99 -pedantic -Wall -Wextra -Werror
 * and links against any reference transport (onehundo_posix to reach a running onehundod,
 * onehundo_stub for headless tests).
 *
 * Usage: port_quickstart [--spectator | --load-state | --cheat]
 *   --spectator   open the session in SPECTATOR mode: the daemon journals and acks every event
 *                 but records no unlock.
 *   --load-state  send ONEHUNDO_SIGNAL_SAVE_STATE_LOAD first, so the session has a fair-play
 *                 violation and its unlocks are SELF_REPORTED even with a trusted-key pack.
 *   --cheat       send ONEHUNDO_SIGNAL_CHEAT_TOGGLE first (a cheat or debug tool was turned on);
 *                 same effect, recorded as cheat_toggle.
 *
 * The socket comes from ipc_endpoint_path, else $ONEHUNDO_SOCKET, else
 * $XDG_RUNTIME_DIR/onehundo.sock, else /tmp/onehundo.sock (POSIX transport).
 */

#include "onehundo/onehundo.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* -------------------------------------------------------------------------- */
/* Thin fail-open wrappers: the game never checks a return value.             */
/* -------------------------------------------------------------------------- */

static onehundo_context_t *g_oh = NULL;

/* session_id NULL: the SDK generates a fresh RFC 4122 v4 UUID for this run. Pass your own UUID
 * instead if you want to log or correlate it; never reuse one across runs. */
static void oh_init(const char *session_id, bool spectator) {
    onehundo_client_config_t cfg;
    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = "example.port_quickstart"; /* the pack's canonical_game_id */
    cfg.producer_id = "port_quickstart_pc";            /* listed in profiles.semantic.producer_ids */
    cfg.session_id = session_id;
    cfg.ingestion_plane = ONEHUNDO_PLANE_SEMANTIC_EVENT;
    cfg.progression_mode = spectator ? ONEHUNDO_PROGRESSION_MODE_SPECTATOR : ONEHUNDO_PROGRESSION_MODE_STANDARD;
    if (onehundo_init(&g_oh, &cfg, sizeof(cfg)) != ONEHUNDO_OK) {
        g_oh = NULL; /* bad config only; a missing daemon still returns ONEHUNDO_OK */
    }
}

static void oh_stat_set(const char *key, int64_t v) { if (g_oh) { (void)onehundo_stat_set(g_oh, key, v); } }
static void oh_stat_inc(const char *key, int64_t d) { if (g_oh) { (void)onehundo_stat_inc(g_oh, key, d); } }
static void oh_state(const char *key, const char *v) { if (g_oh) { (void)onehundo_state_observe(g_oh, key, v); } }
static void oh_unlock(const char *id) { if (g_oh) { (void)onehundo_unlock_request(g_oh, id); } }

/* Call from the port's save-state / rewind restore path (not from normal in-game saves). */
static void oh_on_save_state_loaded(void) {
    if (g_oh) {
        (void)onehundo_emit_lifecycle_signal(g_oh, ONEHUNDO_SIGNAL_SAVE_STATE_LOAD, 0U);
    }
}

/* Call once when the player first turns on a cheat, debug menu or console, noclip, a memory
 * editor or similar. */
static void oh_on_cheat_enabled(void) {
    if (g_oh) {
        (void)onehundo_emit_lifecycle_signal(g_oh, ONEHUNDO_SIGNAL_CHEAT_TOGGLE, 0U);
    }
}

static void oh_shutdown(void) {
    if (g_oh) {
        onehundo_shutdown(g_oh);
        g_oh = NULL;
    }
}

/* -------------------------------------------------------------------------- */
/* Demo only: wait (bounded) for the daemon's EVENT_ACKs so the smoke test     */
/* can print them. A game never waits; it just keeps calling the API.          */
/* -------------------------------------------------------------------------- */

static void report_and_wait_for_acks(void) {
    onehundo_diagnostics_t diag;
    clock_t start = clock();

    if (!g_oh) {
        return;
    }
    memset(&diag, 0, sizeof(diag));
    diag.struct_size = (uint32_t)sizeof(diag);
    for (;;) {
        if (onehundo_get_diagnostics(g_oh, &diag, sizeof(diag)) != ONEHUNDO_OK) {
            return;
        }
        if (!diag.is_connected || diag.events_acked >= diag.events_emitted ||
            (double)(clock() - start) / (double)CLOCKS_PER_SEC > 2.0) {
            break;
        }
    }
    printf("connected=%u emitted=%llu acked=%llu dropped=%llu pending=%u\n",
           (unsigned)diag.is_connected,
           (unsigned long long)diag.events_emitted,
           (unsigned long long)diag.events_acked,
           (unsigned long long)diag.events_dropped,
           (unsigned)diag.pending_queue_depth);
}

int main(int argc, char **argv) {
    const char *flag = (argc > 1) ? argv[1] : "";
    bool spectator = (strcmp(flag, "--spectator") == 0);

    oh_init(NULL, spectator);
    printf("OneHundo SDK %s, mode %s\n", onehundo_version_string(), spectator ? "SPECTATOR" : "STANDARD");

    /* Fair-play signals: this session's unlocks become SELF_REPORTED. */
    if (strcmp(flag, "--load-state") == 0) {
        oh_on_save_state_loaded();
    } else if (strcmp(flag, "--cheat") == 0) {
        oh_on_cheat_enabled();
    }

    /* Gameplay facts. Rules in port_quickstart_pack/achievements/default.json turn them into unlocks. */
    oh_state("area", "town");             /* first_steps   (STATE_OBSERVE rule) */
    oh_stat_set("coins", 12);             /* pocket_money  (STAT rule, >= 10) */
    oh_stat_inc("enemies_defeated", 1);
    oh_stat_inc("enemies_defeated", 2);   /* monster_hunter (STAT rule, >= 3) */
    oh_unlock("boss_down");               /* boss_down     (manifest achievement ID) */

    report_and_wait_for_acks();
    oh_shutdown();
    return 0;
}
