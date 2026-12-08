#include "ha_button.h"

void ha_button_init(ha_button_t *b, uint32_t long_ms) {
    b->long_ms = long_ms;
    b->down = false;
    b->long_sent = false;
    b->down_ms = 0;
}

ha_btn_event_t ha_button_update(ha_button_t *b, bool pressed, int64_t now) {
    if (pressed && !b->down) {
        b->down = true;
        b->long_sent = false;
        b->down_ms = now;
    }
    if (pressed) {
        if (!b->long_sent && now - b->down_ms >= (int64_t)b->long_ms) {
            b->long_sent = true;
            return HA_BTN_LONG;
        }
        return HA_BTN_NONE;
    }
    if (!b->down) return HA_BTN_NONE;
    b->down = false;
    return b->long_sent ? HA_BTN_NONE : HA_BTN_SHORT;
}
