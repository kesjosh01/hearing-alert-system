/*
 * Receiver-side link monitor (2026-12-02): "is the S3 base unit really
 * reachable?" and what to do when it is not.
 *
 * Wi-Fi association alone does not prove that the S3 application answers, so
 * the link counts as UP only while Wi-Fi has an IP AND a valid frame from the
 * S3 (HELLO_ACK, EVENT or TIME_SYNC) arrived within lost_after_ms. The S3
 * answers every HELLO with HELLO_ACK, so a healthy link refreshes at least
 * every HELLO interval.
 *
 *   SEARCHING --heard--> UP --(no S3 frame for lost_after_ms,
 *       |                ^    or Wi-Fi down longer than wifi_grace_ms)--> DOWN
 *       +--(boot_grace_ms without UP)------------------------------------> DOWN
 *                        +------------------heard------------------------ DOWN
 *
 * While not UP, the monitor asks the glue to
 *   - force a Wi-Fi reconnect every reconnect_every_ms if Wi-Fi is up but the
 *     S3 stays silent (stale DHCP/socket state, S3 app restarted), and
 *   - reboot the receiver once reboot_after_ms of continuous outage have
 *     passed, at most max_reboots times in a row (the count must survive the
 *     reboot; it resets on the next UP). A reboot is only requested when the
 *     caller allows it (no alert on screen).
 *
 * Portable C (no ESP-IDF): unit-tested on the host with a simulated clock.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t lost_after_ms;      /* no S3 frame this long (Wi-Fi up) -> DOWN */
    uint32_t wifi_grace_ms;      /* Wi-Fi down this long -> DOWN (short drops tolerated) */
    uint32_t boot_grace_ms;      /* never UP this long after start -> DOWN */
    uint32_t reconnect_every_ms; /* 0 = never force a reconnect */
    uint32_t reboot_after_ms;    /* 0 = never reboot */
    uint8_t max_reboots;         /* consecutive link reboots before giving up */
} ha_link_cfg_t;

typedef enum {
    HA_LINK_SEARCHING = 0, /* since boot, not yet UP and still inside boot_grace */
    HA_LINK_UP,
    HA_LINK_DOWN,
} ha_link_state_t;

typedef struct {
    ha_link_cfg_t cfg;
    ha_link_state_t state;
    bool wifi_up;
    bool heard_any;
    int64_t wifi_down_since;
    int64_t last_heard_ms;
    int64_t unlinked_since;    /* start of the current outage (or boot) */
    int64_t next_reconnect_ms;
    uint8_t reboots;           /* consecutive reboots already used */
    uint32_t ups, downs, reconnects;
} ha_link_t;

typedef struct {
    bool became_up;   /* show "connected" */
    bool became_down; /* show "disconnected" */
    bool reconnect;   /* glue: drop and re-join Wi-Fi */
    bool reboot;      /* glue: persist link->reboots, then restart */
} ha_link_action_t;

/* Fills cfg with ha_config.h defaults. */
void ha_link_default_config(ha_link_cfg_t *cfg);

/* prior_reboots: consecutive link reboots before this boot (0 after power-on). */
void ha_link_init(ha_link_t *l, const ha_link_cfg_t *cfg, int64_t now_ms, uint8_t prior_reboots);

/* Wi-Fi has an IP (true) / lost the association (false). */
void ha_link_wifi(ha_link_t *l, bool up, int64_t now_ms);

/* A valid frame from the S3 arrived. */
void ha_link_heard(ha_link_t *l, int64_t now_ms);

/* Advance the state machine. reboot_allowed=false defers a due reboot. */
ha_link_action_t ha_link_poll(ha_link_t *l, int64_t now_ms, bool reboot_allowed);

/* Absolute time of the next decision (INT64_MAX = only on input). */
int64_t ha_link_deadline(const ha_link_t *l);

const char *ha_link_state_name(ha_link_state_t s);

#ifdef __cplusplus
}
#endif
