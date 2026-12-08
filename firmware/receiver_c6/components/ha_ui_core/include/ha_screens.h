/*
 * The receiver's screens, drawn like the 2026-11 breadboard demo
 * (receiver_demo_final.ino): same 240x240 coordinates and icons. Alert
 * colours match the S3 alert LED (doorbell cyan, fire red, 2026-12-03); the
 * demo's navy/yellow/orange alert colours were dropped for colour-blind users.
 *
 *   IDLE          battery ring and a large % only (no time or date, 2026-12-02)
 *   DOORBELL      black background, cyan bell, "초인종", blinking white rim
 *   FIRE          red/black full-screen blink, white/red warning sign, "긴급"
 *   FIRE_DOORBELL FIRE + a cyan bell badge: a doorbell arrived during a fire
 *   LINK_OK       green check, "본체와 / 연결되었습니다"       (2026-12-02, ~3 s)
 *   LINK_LOST     orange "!", "본체와 연결이 / 끊겼습니다"
 *   LINK_NOT_FOUND orange "!", "본체를 찾을 수 / 없습니다"   (never linked since boot)
 *   BLANK         all black; idle with the backlight off (receiver/xiao, HA_UI_IDLE_BLANK)
 *   LOW_BATTERY   battery outline with a little red, "배터리 부족 / 충전하세요"
 *                 (2026-11-30 receiver2 demo; no vibration)
 *   S3_REBOOT     blue circle with a restart arrow, "본체를 / 재시작합니다"
 *                 (2026-12-08: button held 3 s, request sent; ~3 s)
 *   S3_REBOOT_FAIL orange "!", "재시작 요청 / 실패" (not linked, or no answer)
 * The link screens contain no time or date (2026-12-02 decision).
 *
 * ha_scene_draw() is clip-safe: call it for each band/dirty rectangle.
 */
#pragma once

#include <stdbool.h>

#include "ha_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HA_SCR_IDLE = 0,
    HA_SCR_DOORBELL,
    HA_SCR_FIRE,
    HA_SCR_FIRE_DOORBELL,
    HA_SCR_LINK_OK,
    HA_SCR_LINK_LOST,
    HA_SCR_LINK_NOT_FOUND,
    HA_SCR_BLANK,
    HA_SCR_LOW_BATTERY,
    HA_SCR_S3_REBOOT,
    HA_SCR_S3_REBOOT_FAIL,
    HA_SCR_COUNT
} ha_screen_t;

typedef struct {
    ha_screen_t screen;
    bool blink;          /* animation phase, toggled every HA_UI_BLINK_MS */
    int battery_pct;     /* 0..100, or -1 = not measured */
} ha_scene_t;

#define HA_UI_BLINK_MS 400 /* demo: 400 ms animation step */

void ha_scene_draw(const ha_scene_t *s, ha_canvas_t *c);

const char *ha_screen_name(ha_screen_t s);

#ifdef __cplusplus
}
#endif
