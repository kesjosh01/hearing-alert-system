#include "ha_screens.h"

#include <math.h>
#include <stdio.h>

/* 410 x 502 portrait. The panel corners are rounded, so nothing important is
 * placed within ~40 px of a corner. */
#define W HA_LCD_W
#define H HA_LCD_H
#define CX (W / 2)

/* ------------------------------------------------------------ helpers */

/* Outline of a rectangle, `t` pixels thick, inside (x, y, w, h). */
static void frame(ha_canvas_t *c, int x, int y, int w, int h, int t, uint16_t col) {
    ha_gfx_rect(c, x, y, w, t, col);
    ha_gfx_rect(c, x, y + h - t, w, t, col);
    ha_gfx_rect(c, x, y, t, h, col);
    ha_gfx_rect(c, x + w - t, y, t, h, col);
}

/* Rounded outline: outer rounded rect minus inner one in `bg`. */
static void round_frame(ha_canvas_t *c, int x, int y, int w, int h, int r, int t, uint16_t col,
                        uint16_t bg) {
    ha_gfx_round_rect(c, x, y, w, h, r, col);
    ha_gfx_round_rect(c, x + t, y + t, w - 2 * t, h - 2 * t, r > t ? r - t : 0, bg);
}

/* Bell (main receiver bellIcon), scaled by num/den around (x, y). */
static void bell_icon(ha_canvas_t *c, int x, int y, uint16_t col, int num, int den) {
#define S(v) ((v) * num / den)
    ha_gfx_circle(c, x, y - S(28), S(6), col);                           // knob
    ha_gfx_circle(c, x, y, S(28), col);                                  // dome
    ha_gfx_rect(c, x - S(28), y, S(57), S(25), col);                     // body
    ha_gfx_round_rect(c, x - S(38), y + S(22), S(77), S(10), S(5), col); // rim
    ha_gfx_circle(c, x, y + S(40), S(7), col);                           // clapper
#undef S
}

/* Warning sign (main receiver warnIcon), scaled by num/den. */
static void warn_icon(ha_canvas_t *c, int x, int y, uint16_t col, uint16_t mark, int num,
                      int den) {
#define S(v) ((v) * num / den)
    ha_gfx_triangle(c, x, y - S(45), x - S(52), y + S(42), x + S(52), y + S(42), col);
    ha_gfx_round_rect(c, x - S(6), y - S(15), S(12), S(35), S(5), mark); // "!" bar
    ha_gfx_circle(c, x, y + S(30), S(7), mark);                          // "!" dot
#undef S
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

/* Horizontal battery: body (x, y, w, h) + nub on the right, filled `pct`. */
static void battery_icon(ha_canvas_t *c, int x, int y, int w, int h, int t, int pct,
                         uint16_t outline, uint16_t fill, uint16_t bg) {
    int nub_w = h / 6, nub_h = h * 2 / 5;
    round_frame(c, x, y, w, h, h / 5, t, outline, bg);
    ha_gfx_round_rect(c, x + w, y + (h - nub_h) / 2, nub_w, nub_h, nub_w / 2, outline);
    int gap = t + t / 2 + 2;
    int inner_w = w - 2 * gap, inner_h = h - 2 * gap;
    if (pct > 0) {
        int fw = inner_w * (pct > 100 ? 100 : pct) / 100;
        if (fw < inner_h / 3) fw = inner_h / 3; // always visible when not empty
        ha_gfx_round_rect(c, x + gap, y + gap, fw, inner_h, h / 10, fill);
    }
}

#define HINT_Y 462 /* "버튼을 눌러 끄기" on the alert screens */

/* ------------------------------------------------------------ screens */

/* Watch face: link status, date, time, battery. */
#define WATCH_LINK_Y 70
#define WATCH_DATE_Y 150
#define WATCH_TIME_Y 250
#define WATCH_BATT_Y 362
#define WATCH_BATT_H 64

static void draw_watch(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_BLACK);

    // Link state: coloured dot + short text, centred together.
    const char *lt;
    uint16_t lc;
    switch (s->link) {
    case HA_LINK_UI_UP: lt = "본체 연결됨"; lc = HA_GREEN; break;
    case HA_LINK_UI_DOWN: lt = "연결 끊김"; lc = HA_ORANGE; break;
    default: lt = "연결 중"; lc = HA_GRAY; break;
    }
    int x1, y1, tw, th;
    ha_gfx_text_bounds(&ha_font_body, lt, &x1, &y1, &tw, &th);
    const int dot_r = 10, gap = 14;
    int left = CX - (2 * dot_r + gap + tw) / 2;
    ha_gfx_circle(c, left + dot_r, WATCH_LINK_Y, dot_r, lc);
    ha_gfx_text_center(c, &ha_font_body, lt, left + 2 * dot_r + gap + tw / 2, WATCH_LINK_Y,
                       HA_LGRAY);

    ha_gfx_text_center(c, &ha_font_body, s->date, CX, WATCH_DATE_Y, HA_LGRAY);
    ha_gfx_text_center(c, &ha_font_clock, s->time, CX, WATCH_TIME_Y, HA_WHITE);

    // Battery: icon on the left, % on the right, centred as a group.
    const int bw = 150, bh = WATCH_BATT_H;
    char pct[8];
    uint16_t fill = HA_GREEN;
    if (s->battery_pct >= 0) {
        snprintf(pct, sizeof(pct), "%d%%", s->battery_pct > 100 ? 100 : s->battery_pct);
        if (s->battery_pct <= 20) fill = HA_RED;
        else if (s->battery_pct <= 40) fill = HA_ORANGE;
    } else {
        snprintf(pct, sizeof(pct), "--%%");
    }
    ha_gfx_text_bounds(&ha_font_title, pct, &x1, &y1, &tw, &th);
    const int sp = 34;
    int gx = CX - (bw + bh / 6 + sp + tw) / 2;
    battery_icon(c, gx, WATCH_BATT_Y - bh / 2, bw, bh, 6, s->battery_pct, HA_LGRAY, fill,
                 HA_BLACK);
    ha_gfx_text_center(c, &ha_font_title, pct, gx + bw + bh / 6 + sp + tw / 2, WATCH_BATT_Y,
                       s->battery_pct >= 0 ? HA_WHITE : HA_GRAY);
    if (s->charging) ha_gfx_text_center(c, &ha_font_body, "충전 중", CX, 440, HA_GREEN);
}

static void draw_doorbell(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_NAVY);
    bell_icon(c, CX, 160, HA_YELLOW, 9, 4);
    ha_gfx_text_center(c, &ha_font_big, "초인종", CX, 336, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_body, "버튼을 눌러 끄기", CX, HINT_Y, HA_LGRAY);
    if (s->blink) frame(c, 0, 0, W, H, 16, HA_WHITE); // blinking frame (main: rim blink)
}

static void draw_fire(const ha_scene_t *s, ha_canvas_t *c, bool doorbell_badge) {
    // An alert starts with the "on" (red) frame; blink=false is that frame.
    bool on = !s->blink;
    uint16_t bg = on ? HA_RED : HA_BLACK;
    ha_gfx_fill(c, bg);
    warn_icon(c, CX, 156, on ? HA_YELLOW : HA_ORANGE, bg, 12, 5);
    ha_gfx_text_center(c, &ha_font_huge, "긴급", CX, 336, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_body, "버튼을 눌러 끄기", CX, HINT_Y, HA_WHITE);
    if (doorbell_badge) {
        // Steady white badge with a navy bell (upper right, clear of the corner).
        ha_gfx_circle(c, 330, 92, 50, HA_WHITE);
        bell_icon(c, 330, 88, HA_NAVY, 4, 5);
    }
}

static void draw_low_battery(const ha_scene_t *s, ha_canvas_t *c) {
    (void)s;
    ha_gfx_fill(c, HA_BLACK);
    battery_icon(c, CX - 120, 160 - 60, 220, 120, 10, 8, HA_WHITE, HA_RED, HA_BLACK);
    ha_gfx_text_center(c, &ha_font_title, "배터리 부족", CX, 310, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_body, "충전하세요", CX, 385, HA_LGRAY);
}

#define LINK_ICON_Y 160
#define LINK_ICON_R 76
#define LINK_LINE1_Y 310
#define LINK_LINE2_Y 380

static void draw_link(const ha_scene_t *s, ha_canvas_t *c) {
    ha_gfx_fill(c, HA_BLACK);
    const char *l1, *l2;
    if (s->screen == HA_SCR_LINK_OK) {
        ha_gfx_circle(c, CX, LINK_ICON_Y, LINK_ICON_R, HA_GREEN);
        thick_line(c, CX - 36, LINK_ICON_Y + 2, CX - 10, LINK_ICON_Y + 28, 18, HA_WHITE);
        thick_line(c, CX - 10, LINK_ICON_Y + 28, CX + 38, LINK_ICON_Y - 24, 18, HA_WHITE);
        l1 = "본체와";
        l2 = "연결되었습니다";
    } else {
        ha_gfx_circle(c, CX, LINK_ICON_Y, LINK_ICON_R, HA_ORANGE);
        ha_gfx_round_rect(c, CX - 10, LINK_ICON_Y - 48, 21, 64, 10, HA_BLACK); // "!" bar
        ha_gfx_circle(c, CX, LINK_ICON_Y + 38, 12, HA_BLACK);                  // "!" dot
        bool never = s->screen == HA_SCR_LINK_NOT_FOUND;
        l1 = never ? "본체를 찾을 수" : "본체와 연결이";
        l2 = never ? "없습니다" : "끊겼습니다";
    }
    ha_gfx_text_center(c, &ha_font_title, l1, CX, LINK_LINE1_Y, HA_WHITE);
    ha_gfx_text_center(c, &ha_font_title, l2, CX, LINK_LINE2_Y, HA_WHITE);
}

void ha_scene_draw(const ha_scene_t *s, ha_canvas_t *c) {
    switch (s->screen) {
    case HA_SCR_WATCH: draw_watch(s, c); break;
    case HA_SCR_DOORBELL: draw_doorbell(s, c); break;
    case HA_SCR_FIRE: draw_fire(s, c, false); break;
    case HA_SCR_FIRE_DOORBELL: draw_fire(s, c, true); break;
    case HA_SCR_LOW_BATTERY: draw_low_battery(s, c); break;
    case HA_SCR_LINK_OK:
    case HA_SCR_LINK_LOST:
    case HA_SCR_LINK_NOT_FOUND: draw_link(s, c); break;
    case HA_SCR_BLANK:
    default: ha_gfx_fill(c, HA_BLACK); break;
    }
}

bool ha_screen_blinks(ha_screen_t s) {
    return s == HA_SCR_DOORBELL || s == HA_SCR_FIRE || s == HA_SCR_FIRE_DOORBELL;
}

const char *ha_screen_name(ha_screen_t s) {
    switch (s) {
    case HA_SCR_BLANK: return "BLANK";
    case HA_SCR_WATCH: return "WATCH";
    case HA_SCR_DOORBELL: return "DOORBELL";
    case HA_SCR_FIRE: return "FIRE";
    case HA_SCR_FIRE_DOORBELL: return "FIRE+DOORBELL";
    case HA_SCR_LOW_BATTERY: return "LOW_BATTERY";
    case HA_SCR_LINK_OK: return "LINK_OK";
    case HA_SCR_LINK_LOST: return "LINK_LOST";
    case HA_SCR_LINK_NOT_FOUND: return "LINK_NOT_FOUND";
    default: return "?";
    }
}
