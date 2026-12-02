#include "ha_presenter.h"

#include <stdio.h>
#include <string.h>

#include "ha_events.h"

/* --------------------------------------------------------- presenter */

static const ha_ui_cmd_t k_keep = {HA_UI_KEEP, false};

static int64_t hold_until(int64_t now, uint32_t hold_ms) {
    return hold_ms ? now + (int64_t)hold_ms : INT64_MAX;
}

static ha_screen_t fire_screen(const ha_presenter_t *p) {
    return p->doorbell_too ? HA_SCR_FIRE_DOORBELL : HA_SCR_FIRE;
}

void ha_presenter_init(ha_presenter_t *p, const ha_presenter_cfg_t *cfg) {
    memset(p, 0, sizeof(*p));
    p->cfg = *cfg;
    p->state = HA_UI_IDLE;
    p->notice = HA_SCR_BLANK;
    p->until_ms = INT64_MAX;
}

bool ha_ui_state_is_alert(ha_ui_state_t s) {
    return s == HA_UI_DOORBELL || s == HA_UI_FIRE;
}

static ha_ui_cmd_t to_idle(ha_presenter_t *p) {
    p->state = HA_UI_IDLE;
    p->doorbell_too = false;
    p->until_ms = INT64_MAX;
    return (ha_ui_cmd_t){HA_SCR_BLANK, false};
}

ha_ui_cmd_t ha_presenter_on_alert(ha_presenter_t *p, uint32_t event_id, int64_t now) {
    switch (event_id) {
    case HA_EVENT_FIRE_ALARM:
        // A doorbell that was on screen is cut off but stays visible as a badge.
        if (p->state == HA_UI_DOORBELL) p->doorbell_too = true;
        p->state = HA_UI_FIRE;
        p->until_ms = hold_until(now, p->cfg.fire_hold_ms);
        return (ha_ui_cmd_t){fire_screen(p), true};
    case HA_EVENT_DOORBELL:
        if (p->state == HA_UI_FIRE) {
            // Fire keeps priority (hold time unchanged).
            p->doorbell_too = true;
            return (ha_ui_cmd_t){HA_SCR_FIRE_DOORBELL, true};
        }
        p->state = HA_UI_DOORBELL;
        p->until_ms = hold_until(now, p->cfg.doorbell_hold_ms);
        return (ha_ui_cmd_t){HA_SCR_DOORBELL, true};
    default:
        return k_keep; // no screen for it
    }
}

ha_ui_cmd_t ha_presenter_on_button(ha_presenter_t *p, int64_t now) {
    if (p->state == HA_UI_IDLE) {
        // Black screen -> watch face for a while.
        p->state = HA_UI_WATCH;
        p->until_ms = hold_until(now, p->cfg.watch_show_ms);
        return (ha_ui_cmd_t){HA_SCR_WATCH, false};
    }
    // Alert, notice or watch face -> idle.
    return to_idle(p);
}

ha_ui_cmd_t ha_presenter_on_touch(ha_presenter_t *p, int64_t now) {
    if (ha_ui_state_is_alert(p->state)) return k_keep; // only the button dismisses alerts
    return ha_presenter_on_button(p, now);
}

ha_ui_cmd_t ha_presenter_on_tick(ha_presenter_t *p, int64_t now) {
    if (p->state != HA_UI_IDLE && now >= p->until_ms) return to_idle(p);
    return k_keep;
}

static bool notice_allowed(const ha_presenter_t *p) {
    return p->state == HA_UI_IDLE || p->state == HA_UI_WATCH || p->state == HA_UI_NOTICE;
}

ha_ui_cmd_t ha_presenter_on_low_battery(ha_presenter_t *p, int64_t now) {
    if (!notice_allowed(p)) return k_keep;
    p->state = HA_UI_LOW_BATTERY;
    p->until_ms = hold_until(now, p->cfg.lowbat_show_ms);
    return (ha_ui_cmd_t){HA_SCR_LOW_BATTERY, false};
}

ha_ui_cmd_t ha_presenter_on_link(ha_presenter_t *p, bool up, bool never_linked, int64_t now) {
    uint32_t ms = up ? p->cfg.link_ok_ms : p->cfg.link_lost_ms;
    if (!notice_allowed(p) || ms == 0) return k_keep;
    p->state = HA_UI_NOTICE;
    p->notice = up ? HA_SCR_LINK_OK : never_linked ? HA_SCR_LINK_NOT_FOUND : HA_SCR_LINK_LOST;
    p->until_ms = now + (int64_t)ms;
    return (ha_ui_cmd_t){p->notice, false};
}

int64_t ha_presenter_deadline(const ha_presenter_t *p) {
    return p->state == HA_UI_IDLE ? INT64_MAX : p->until_ms;
}

ha_screen_t ha_presenter_screen(const ha_presenter_t *p) {
    switch (p->state) {
    case HA_UI_FIRE: return fire_screen(p);
    case HA_UI_DOORBELL: return HA_SCR_DOORBELL;
    case HA_UI_WATCH: return HA_SCR_WATCH;
    case HA_UI_LOW_BATTERY: return HA_SCR_LOW_BATTERY;
    case HA_UI_NOTICE: return p->notice;
    default: return HA_SCR_BLANK;
    }
}

/* ------------------------------------------------------- low battery */

void ha_batt_mon_init(ha_batt_mon_t *m, const ha_batt_mon_cfg_t *cfg) {
    memset(m, 0, sizeof(*m));
    m->cfg = *cfg;
    if (m->cfg.need == 0) m->cfg.need = 1;
}

void ha_batt_mon_update(ha_batt_mon_t *m, int mv) {
    if (mv < 0 || mv < m->cfg.none_mv) return; // no battery reading: change nothing
    if (!m->low) {
        m->below = mv < m->cfg.low_mv ? (uint8_t)(m->below + (m->below < 255)) : 0;
        if (m->below >= m->cfg.need) {
            m->low = true;
            m->shown = false;
        }
    } else if (mv > m->cfg.ok_mv) {
        m->low = false; // charged (or charging)
        m->below = 0;
    }
}

bool ha_batt_mon_due(const ha_batt_mon_t *m, int64_t now) {
    if (!m->low) return false;
    if (!m->shown) return true;
    return m->cfg.repeat_ms && now - m->shown_ms >= (int64_t)m->cfg.repeat_ms;
}

void ha_batt_mon_shown(ha_batt_mon_t *m, int64_t now) {
    m->shown = true;
    m->shown_ms = now;
}

/* -------------------------------------------------------- watch text */

static int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/* Days since 1970-01-01 -> civil date (H. Hinnant's algorithm). */
static void civil_from_days(int64_t z, int *y, int *m, int *d) {
    z += 719468;
    int64_t era = floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

void ha_watch_format(int64_t utc_ms, int utc_offset_min, char time_out[8], char date_out[32]) {
    static const char *const k_wday[] = {"일", "월", "화", "수", "목", "금", "토"};
    int64_t local_s = floor_div(utc_ms, 1000) + (int64_t)utc_offset_min * 60;
    int64_t days = floor_div(local_s, 86400);
    int64_t sod = local_s - days * 86400;
    int y, m, d;
    civil_from_days(days, &y, &m, &d);
    int wday = (int)(((days % 7) + 7 + 4) % 7); // 1970-01-01 was a Thursday
    snprintf(time_out, 8, "%02d:%02d", (int)(sod / 3600), (int)((sod / 60) % 60));
    snprintf(date_out, 32, "%d월 %d일 %s", m, d, k_wday[wday]);
}

void ha_watch_format_unknown(char time_out[8], char date_out[32]) {
    snprintf(time_out, 8, "--:--");
    snprintf(date_out, 32, "시간 없음");
}

int64_t ha_watch_ms_to_next_minute(int64_t utc_ms, int utc_offset_min) {
    int64_t local_ms = utc_ms + (int64_t)utc_offset_min * 60000;
    int64_t into = local_ms - floor_div(local_ms, 60000) * 60000;
    return 60000 - into;
}

/* Civil date -> days since 1970-01-01 (H. Hinnant's algorithm). */
static int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool ha_watch_build_time_utc(const char *date, const char *time, int utc_offset_min,
                             int64_t *utc_ms) {
    static const char k_mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {0};
    int d, y, hh, mm, ss;
    if (sscanf(date, "%3s %d %d", mon, &d, &y) != 3 || sscanf(time, "%d:%d:%d", &hh, &mm, &ss) != 3)
        return false;
    const char *hit = strstr(k_mon, mon);
    if (!hit || (hit - k_mon) % 3) return false;
    int m = (int)((hit - k_mon) / 3) + 1;
    int64_t local_s = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss;
    *utc_ms = (local_s - (int64_t)utc_offset_min * 60) * 1000;
    return true;
}

int ha_battery_pct(int mv, int empty_mv, int full_mv) {
    if (full_mv <= empty_mv) return -1;
    if (mv <= empty_mv) return 0;
    if (mv >= full_mv) return 100;
    return (int)(((long)(mv - empty_mv) * 100 + (full_mv - empty_mv) / 2) / (full_mv - empty_mv));
}
