#include "ha_link.h"

#include <string.h>

#include "ha_config.h"

#define NEVER INT64_MAX

void ha_link_default_config(ha_link_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->lost_after_ms = HA_LINK_LOST_MS;
    cfg->wifi_grace_ms = HA_LINK_WIFI_GRACE_MS;
    cfg->boot_grace_ms = HA_LINK_BOOT_GRACE_MS;
    cfg->reconnect_every_ms = HA_LINK_RECONNECT_MS;
    cfg->reboot_after_ms = HA_LINK_REBOOT_MS;
    cfg->max_reboots = HA_LINK_MAX_REBOOTS;
}

void ha_link_init(ha_link_t *l, const ha_link_cfg_t *cfg, int64_t now_ms, uint8_t prior_reboots) {
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    l->state = HA_LINK_SEARCHING;
    l->wifi_down_since = now_ms;
    l->unlinked_since = now_ms;
    l->next_reconnect_ms = cfg->reconnect_every_ms ? now_ms + cfg->reconnect_every_ms : NEVER;
    l->reboots = prior_reboots;
}

void ha_link_wifi(ha_link_t *l, bool up, int64_t now_ms) {
    if (up == l->wifi_up) return;
    l->wifi_up = up;
    if (!up) l->wifi_down_since = now_ms;
}

void ha_link_heard(ha_link_t *l, int64_t now_ms) {
    l->heard_any = true;
    l->last_heard_ms = now_ms;
}

/* UP may continue: Wi-Fi up with a recent S3 frame, or a short Wi-Fi drop. */
static bool healthy(const ha_link_t *l, int64_t now_ms) {
    if (!l->heard_any || now_ms - l->last_heard_ms > (int64_t)l->cfg.lost_after_ms) return false;
    if (l->wifi_up) return true;
    return l->state == HA_LINK_UP && now_ms - l->wifi_down_since < (int64_t)l->cfg.wifi_grace_ms;
}

ha_link_action_t ha_link_poll(ha_link_t *l, int64_t now_ms, bool reboot_allowed) {
    ha_link_action_t a = {0};
    bool ok = healthy(l, now_ms);
    // A frame heard while Wi-Fi is down (cannot happen on the radio, only in
    // odd event orderings) must not raise the link: UP needs Wi-Fi.
    if (l->state != HA_LINK_UP && ok && l->wifi_up) {
        l->state = HA_LINK_UP;
        l->reboots = 0;
        ++l->ups;
        a.became_up = true;
        return a;
    }
    if (l->state == HA_LINK_UP) {
        if (ok) return a;
        l->state = HA_LINK_DOWN;
        l->unlinked_since = now_ms;
        l->next_reconnect_ms =
            l->cfg.reconnect_every_ms ? now_ms + l->cfg.reconnect_every_ms : NEVER;
        ++l->downs;
        a.became_down = true;
        return a;
    }
    if (l->state == HA_LINK_SEARCHING &&
        now_ms - l->unlinked_since >= (int64_t)l->cfg.boot_grace_ms) {
        l->state = HA_LINK_DOWN; // outage counted from boot
        ++l->downs;
        a.became_down = true;
    }
    // Not UP. Wi-Fi down is retried by the driver glue on its own; a forced
    // reconnect only helps when Wi-Fi claims to be up but the S3 is silent.
    if (now_ms >= l->next_reconnect_ms) {
        l->next_reconnect_ms = now_ms + l->cfg.reconnect_every_ms;
        if (l->wifi_up) {
            a.reconnect = true;
            ++l->reconnects;
        }
    }
    if (l->cfg.reboot_after_ms && reboot_allowed && l->reboots < l->cfg.max_reboots &&
        now_ms - l->unlinked_since >= (int64_t)l->cfg.reboot_after_ms) {
        ++l->reboots;
        a.reboot = true;
    }
    return a;
}

static void earliest(int64_t *d, int64_t t) {
    if (t < *d) *d = t;
}

int64_t ha_link_deadline(const ha_link_t *l) {
    int64_t d = NEVER;
    if (l->state == HA_LINK_UP) {
        if (l->heard_any) earliest(&d, l->last_heard_ms + (int64_t)l->cfg.lost_after_ms + 1);
        if (!l->wifi_up) earliest(&d, l->wifi_down_since + (int64_t)l->cfg.wifi_grace_ms);
        return d;
    }
    if (l->state == HA_LINK_SEARCHING)
        earliest(&d, l->unlinked_since + (int64_t)l->cfg.boot_grace_ms);
    earliest(&d, l->next_reconnect_ms);
    if (l->cfg.reboot_after_ms && l->reboots < l->cfg.max_reboots)
        earliest(&d, l->unlinked_since + (int64_t)l->cfg.reboot_after_ms);
    return d;
}

const char *ha_link_state_name(ha_link_state_t s) {
    switch (s) {
    case HA_LINK_SEARCHING: return "SEARCHING";
    case HA_LINK_UP: return "UP";
    case HA_LINK_DOWN: return "DOWN";
    }
    return "?";
}
