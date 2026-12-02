/*
 * Screens of the AMOLED sub receiver (Waveshare ESP32-C6-Touch-AMOLED-2.06,
 * 410 x 502 portrait). New design 2026-12-02; colours and icons follow the
 * main receiver (navy + yellow bell, red/black fire blink, warning sign) so
 * both devices look like one product.
 *
 *   BLANK          all black, panel off (idle)
 *   WATCH          link status, date, HH:MM, battery bar + %, "충전 중"
 *   DOORBELL       navy, large yellow bell, "초인종", blinking white frame,
 *                  hint "버튼을 눌러 끄기"
 *   FIRE           red/black full-screen blink, warning sign, "긴급", hint
 *   FIRE_DOORBELL  FIRE + a white bell badge: a doorbell arrived during a fire
 *   LOW_BATTERY    battery outline with a little red, "배터리 부족", "충전하세요"
 *   LINK_OK        green check, "본체와 / 연결되었습니다"
 *   LINK_LOST      orange "!", "본체와 연결이 / 끊겼습니다"
 *   LINK_NOT_FOUND orange "!", "본체를 찾을 수 / 없습니다" (never linked since boot)
 *
 * ha_scene_draw() is clip-safe: call it for each band of rows.
 */
#pragma once

#include <stdbool.h>

#include "ha_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HA_SCR_BLANK = 0,
    HA_SCR_WATCH,
    HA_SCR_DOORBELL,
    HA_SCR_FIRE,
    HA_SCR_FIRE_DOORBELL,
    HA_SCR_LOW_BATTERY,
    HA_SCR_LINK_OK,
    HA_SCR_LINK_LOST,
    HA_SCR_LINK_NOT_FOUND,
    HA_SCR_COUNT
} ha_screen_t;

typedef enum {
    HA_LINK_UI_SEARCHING = 0, /* not linked yet since boot */
    HA_LINK_UI_UP,
    HA_LINK_UI_DOWN,
} ha_link_ui_t;

typedef struct {
    ha_screen_t screen;
    bool blink;          /* animation phase, toggled every HA_UI_BLINK_MS */
    char time[8];        /* "HH:MM" or "--:--" */
    char date[32];       /* "12월 2일 수" or "시간 없음" */
    int battery_pct;     /* 0..100, or -1 = not measured */
    bool charging;       /* PMU reports charging */
    ha_link_ui_t link;   /* shown on the watch face */
} ha_scene_t;

#define HA_UI_BLINK_MS 400 /* same animation step as the main receiver */

void ha_scene_draw(const ha_scene_t *s, ha_canvas_t *c);

/* Screens with an animation (redrawn every HA_UI_BLINK_MS). */
bool ha_screen_blinks(ha_screen_t s);

const char *ha_screen_name(ha_screen_t s);

#ifdef __cplusplus
}
#endif
