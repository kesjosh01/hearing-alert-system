#include "detection.h"

void ha_presence_update(ha_presence_t *state, const uint8_t score[3],
                        const uint8_t cuts[2], const uint8_t required_hits[2],
                        unsigned fire_window_ticks, bool fire_requires_argmax, bool present[2]) {
    unsigned winner = 0;
    for (unsigned i = 1; i < 3; ++i)
        if (score[i] > score[winner]) winner = i;

    const unsigned masks[] = {(1u << fire_window_ticks) - 1u, 7u};
    for (unsigned i = 0; i < 2; ++i) {
        bool rank_ok = winner == i || (i == 0 && !fire_requires_argmax);
        bool hit = rank_ok && score[i] > 0 && score[i] >= cuts[i];
        uint8_t votes = ((state->votes[i] << 1) | hit) & masks[i];
        state->votes[i] = votes;
        unsigned hits = (votes & 1u) + ((votes >> 1) & 1u) + (votes >> 2);
        present[i] = hits >= required_hits[i];
    }
}

bool ha_episode_update(ha_episode_t *state, bool present, int64_t now_ms,
                       unsigned rearm_ms, unsigned repeat_ms, unsigned max_alerts) {
    if (state->cooling && now_ms - state->quiet_since_ms >= rearm_ms)
        *state = (ha_episode_t){0};
    if (!present) {
        if (state->alerts && !state->cooling) {
            state->cooling = true;
            state->quiet_since_ms = now_ms;
        }
        return false;
    }
    state->cooling = false;
    if (state->alerts && (!repeat_ms || state->alerts >= max_alerts ||
                          now_ms - state->last_alert_ms < repeat_ms))
        return false;
    ++state->alerts;
    state->last_alert_ms = now_ms;
    return true;
}

void ha_episode_gap(ha_episode_t *state, int64_t now_ms) {
    // Missing samples prove neither presence nor silence. Keep the episode and
    // start measuring absence again from the first valid negative decision.
    state->cooling = false;
    if (state->alerts) state->last_alert_ms = now_ms;
}
