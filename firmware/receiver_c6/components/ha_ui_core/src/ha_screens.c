#include "ha_screens.h"

#include <math.h>
#include <stdio.h>

#define CX 120
#define CY 120

/* Battery ring: demo drawArcDots(112, from, to, 3, colour): a dot every 1.5
 * degrees from 12 o'clock, clockwise; 0..360 inclusive = 241 dots. */
#define ARC_R 112
#define ARC_DOTS 241
#define ARC_DOT_R 3

static int16_t s_arc_x[ARC_DOTS], s_arc_y[ARC_DOTS];
static bool s_arc_ready;

static void arc_init(void) {
    if (s_arc_ready) return;
    for (int i = 0; i < ARC_DOTS; ++i) {
        double rad = (i * 1.5) * 3.14159265358979323846 / 180.0;
        // Arduino casts the float sum to int (truncation toward zero).
        s_arc_x[i] = (int16_t)(CX + ARC_R * sin(rad));
        s_arc_y[i] = (int16_t)(CY - ARC_R * cos(rad));
    }
    s_arc_ready = true;
}

static void arc_dots(ha_canvas_t *c, int n, uint16_t color) {
    for (int i = 0; i < n && i < ARC_DOTS; ++i)
        ha_gfx_circle(c, s_arc_x[i], s_arc_y[i], ARC_DOT_R, color);
}

/* Bell (demo bellIcon), scaled by num/den around (x, y). */
static void bell_icon(ha_canvas_t *c, int x, int y, uint16_t col, int num, int den) {
#define S(v) ((v) * num / den)
    ha_gfx_circle(c, x, y - S(28), S(6), col);                           // knob
    ha_gfx_circle(c, x, y, S(28), col);                                  // dome
    ha_gfx_rect(c, x - S(28), y, S(57), S(25), col);                     // body
    ha_gfx_round_rect(c, x - S(38), y + S(22), S(77), S(10), S(5), col); // rim
    ha_gfx_circle(c, x, y + S(40), S(7), col);                           // clapper
#undef S
}

/* Warning sign (demo warnIcon). */
static void warn_icon(ha_canvas_t *c, int x, int y, uint16_t col, uint16_t mark) {
    ha_gfx_triangle(c, x, y - 45, x - 52, y + 42, x + 52, y + 42, col);
    ha_gfx_rect(c, x - 6, y - 15, 12, 35, mark); // "!" bar
    ha_gfx_circle(c, x, y + 30, 7, mark);        // "!" dot
}

/* Stroke of width w from (x0,y0) to (x1,y1) with round ends (two triangles). */
static void thick_line(ha_canvas_t *c, int x0, int y0, int x1, int y1, int w, uint16_t col) {
    double dx = x1 - x0, dy = y1 - y0, len = sqrt(dx * dx + dy * dy);
    if (len <= 0) return;
    int ox = (int)lround(-dy / len * w / 2.0), oy = (int)lround(dx / len * w / 2.0);
    ha_gfx_triangle(c, x0 + ox, y0 + oy, x1 + ox, y1 + oy, x1 - ox, y1 - oy, col);
    ha_gfx_triangle(c, x0 + ox, y0 + oy, x1 - ox, y1 - oy, x0 - ox, y0 - oy, col);
    ha_gfx_circle(c, x0, y0, w / 2, col);
    ha_gfx_circle(c, x1, y1, w / 2, col);
}

#define LINK_ICON_Y 74
#define LINK_LINE1_Y 142
#define LINK_LINE2_Y 175

static void draw_link(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_BLACK);
    const char *l1, *l2;
    if (s->screen == HA_SCR_LINK_OK) {
        ha_gfx_circle(c, CX, LINK_ICON_Y, 38, HA_GREEN);
        thick_line(c, CX - 18, LINK_ICON_Y + 1, CX - 5, LINK_ICON_Y + 14, 9, HA_WHITE);
        thick_line(c, CX - 5, LINK_ICON_Y + 14, CX + 19, LINK_ICON_Y - 12, 9, HA_WHITE);
        l1 = "본체와";
        l2 = "연결되었습니다";
    } else {
        ha_gfx_circle(c, CX, LINK_ICON_Y, 38, HA_ORANGE);
        ha_gfx_round_rect(c, CX - 5, LINK_ICON_Y - 24, 11, 32, 5, HA_BLACK); // "!" bar
        ha_gfx_circle(c, CX, LINK_ICON_Y + 19, 6, HA_BLACK);                  // "!" dot
        bool never = s->screen == HA_SCR_LINK_NOT_FOUND;
        l1 = never ? "본체를 찾을 수" : "본체와 연결이";
        l2 = never ? "없습니다" : "끊겼습니다";
    }
    ha_gfx_text_center(c, &ha_font_notice, l1, CX, LINK_LINE1_Y, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_notice, l2, CX, LINK_LINE2_Y, HA_WHITE);
}

/* Low battery (receiver2 demo drawLowBattery): outlined battery with a small
 * red charge, then two lines like the link notices. No vibration with it. */
static void draw_low_battery(ha_canvas_t *c) {
    const int x = CX - 48, y = LINK_ICON_Y - 23;
    ha_gfx_fill(c, HA_BLACK);
    for (int i = 0; i < 3; ++i) { // 3 px outline, 90 x 46
        ha_gfx_rect(c, x + i, y + i, 90 - 2 * i, 1, HA_WHITE);
        ha_gfx_rect(c, x + i, y + 45 - i, 90 - 2 * i, 1, HA_WHITE);
        ha_gfx_rect(c, x + i, y + i, 1, 46 - 2 * i, HA_WHITE);
        ha_gfx_rect(c, x + 89 - i, y + i, 1, 46 - 2 * i, HA_WHITE);
    }
    ha_gfx_rect(c, x + 90, y + 13, 8, 20, HA_WHITE); // + terminal
    ha_gfx_rect(c, x + 6, y + 6, 18, 34, HA_RED);    // what is left
    ha_gfx_text_center(c, &ha_font_notice, "배터리 부족", CX, LINK_LINE1_Y, HA_YELLOW);
    ha_gfx_text_center(c, &ha_font_notice, "충전하세요", CX, LINK_LINE2_Y, HA_WHITE);
}

/* S3 restart (2026-12-08): the request notice (blue, circular arrow) and its
 * failure (orange "!" like the link-lost screens), two lines below. */
static void draw_s3_reboot(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_BLACK);
    const char *l1, *l2;
    if (s->screen == HA_SCR_S3_REBOOT) {
        ha_gfx_circle(c, CX, LINK_ICON_Y, 38, HA_BLUE);
        ha_gfx_annulus(c, CX, LINK_ICON_Y, 15, 23, HA_WHITE);           // arrow ring
        ha_gfx_rect(c, CX, LINK_ICON_Y - 25, 26, 17, HA_BLUE);          // gap at 1-2 o'clock
        ha_gfx_triangle(c, CX - 2, LINK_ICON_Y - 30, CX - 2, LINK_ICON_Y - 8, // arrow head
                        CX + 13, LINK_ICON_Y - 19, HA_WHITE);
        l1 = "본체를";
        l2 = "재시작합니다";
    } else {
        ha_gfx_circle(c, CX, LINK_ICON_Y, 38, HA_ORANGE);
        ha_gfx_round_rect(c, CX - 5, LINK_ICON_Y - 24, 11, 32, 5, HA_BLACK); // "!" bar
        ha_gfx_circle(c, CX, LINK_ICON_Y + 19, 6, HA_BLACK);                  // "!" dot
        l1 = "재시작 요청";
        l2 = "실패";
    }
    ha_gfx_text_center(c, &ha_font_notice, l1, CX, LINK_LINE1_Y, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_notice, l2, CX, LINK_LINE2_Y, HA_WHITE);
}

/* Idle: the demo's battery ring plus the percentage in large digits. */
static void draw_idle(const ha_scene_t *s, ha_canvas_t *c) {
    arc_init();
    ha_gfx_fill(c, HA_BLACK);
    arc_dots(c, ARC_DOTS, HA_DGRAY); // track
    if (s->battery_pct >= 0) {
        int p = s->battery_pct > 100 ? 100 : s->battery_pct;
        // Same dot count as the demo loop: a = 0, 1.5, ... <= 360 * p / 100.
        arc_dots(c, (int)((360.0 * p / 100.0) / 1.5) + 1, HA_GREEN);
        char pct[8];
        snprintf(pct, sizeof(pct), "%d%%", p);
        ha_gfx_text_center(c, &ha_font_digits, pct, CX, CY, HA_GREEN);
    } else {
        ha_gfx_text_center(c, &ha_font_digits, "--%", CX, CY, HA_GRAY); // not measured
    }
}

static void draw_doorbell(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_BLACK);
    bell_icon(c, CX, 90, HA_TEAL, 1, 1); // same colour as the doorbell LED
    ha_gfx_text_center(c, &ha_font_medium, "초인종", CX, 172, HA_WHITE);
    ha_gfx_annulus(c, CX, CY, 112, 119, s->blink ? HA_WHITE : HA_BLACK); // rim blink
}

static void draw_fire(const ha_scene_t *s, ha_canvas_t *c, bool doorbell_badge) {
    // Demo starts an alert with the "on" (red) frame; blink=false is that frame.
    bool on = !s->blink;
    uint16_t bg = on ? HA_RED : HA_BLACK;
    ha_gfx_fill(c, bg);
    warn_icon(c, CX, 88, on ? HA_WHITE : HA_RED, bg); // red like the fire LED
    ha_gfx_text_center(c, &ha_font_large, "긴급", CX, 172, HA_WHITE);
    if (doorbell_badge) {
        // Steady doorbell-cyan badge with a black bell (upper right, inside the circle).
        ha_gfx_circle(c, 186, 60, 24, HA_TEAL);
        bell_icon(c, 186, 58, HA_BLACK, 2, 5);
    }
}

void ha_scene_draw(const ha_scene_t *s, ha_canvas_t *c) {
    switch (s->screen) {
    case HA_SCR_DOORBELL: draw_doorbell(s, c); break;
    case HA_SCR_FIRE: draw_fire(s, c, false); break;
    case HA_SCR_FIRE_DOORBELL: draw_fire(s, c, true); break;
    case HA_SCR_LINK_OK:
    case HA_SCR_LINK_LOST:
    case HA_SCR_LINK_NOT_FOUND: draw_link(s, c); break;
    case HA_SCR_BLANK: ha_gfx_fill(c, HA_BLACK); break;
    case HA_SCR_LOW_BATTERY: draw_low_battery(c); break;
    case HA_SCR_S3_REBOOT:
    case HA_SCR_S3_REBOOT_FAIL: draw_s3_reboot(s, c); break;
    case HA_SCR_IDLE:
    default: draw_idle(s, c); break;
    }
}

const char *ha_screen_name(ha_screen_t s) {
    switch (s) {
    case HA_SCR_IDLE: return "IDLE";
    case HA_SCR_DOORBELL: return "DOORBELL";
    case HA_SCR_FIRE: return "FIRE";
    case HA_SCR_FIRE_DOORBELL: return "FIRE+DOORBELL";
    case HA_SCR_LINK_OK: return "LINK_OK";
    case HA_SCR_LINK_LOST: return "LINK_LOST";
    case HA_SCR_LINK_NOT_FOUND: return "LINK_NOT_FOUND";
    case HA_SCR_BLANK: return "BLANK";
    case HA_SCR_LOW_BATTERY: return "LOW_BATTERY";
    case HA_SCR_S3_REBOOT: return "S3_REBOOT";
    case HA_SCR_S3_REBOOT_FAIL: return "S3_REBOOT_FAIL";
    default: return "?";
    }
}
