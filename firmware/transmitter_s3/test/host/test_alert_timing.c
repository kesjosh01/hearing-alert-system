#include <assert.h>
#include <stdio.h>

#include "alert_timing.h"

enum { HOP_MS = 500, LIMIT_MS = 16500 };

static ha_timed_alerts_t tick(ha_alert_timing_t *state, int64_t ms, bool fire_vote,
                             bool bell_vote, bool fire_present, bool bell_present) {
    return ha_alert_timing_update(state, ms, LIMIT_MS, HOP_MS,
                                  fire_vote, bell_vote, fire_present, bell_present);
}

static void short_bell_confirms_after_sound_ends(void) {
    ha_alert_timing_t state = {0};
    assert(!tick(&state, 0, false, true, false, false).doorbell_confirmed);
    assert(!tick(&state, 500, false, true, false, false).doorbell_confirmed);
    assert(!tick(&state, 1000, false, true, false, true).doorbell_confirmed);
    assert(!tick(&state, 1500, false, false, false, false).doorbell_confirmed);
    assert(tick(&state, 2000, false, false, false, false).doorbell_confirmed);
    assert(!tick(&state, 2500, false, false, false, false).doorbell_confirmed);
}

static void ambiguous_bell_stays_latched_during_silence(void) {
    ha_alert_timing_t state = {0};
    assert(!tick(&state, 0, true, false, false, false).fire_present);
    tick(&state, 500, false, true, false, false);
    tick(&state, 1000, false, true, false, false);
    tick(&state, 1500, false, true, false, true);
    for (int ms = 2000; ms < LIMIT_MS; ms += HOP_MS) {
        ha_timed_alerts_t timed = tick(&state, ms, false, false, false, false);
        assert(!timed.doorbell_confirmed && !timed.fire_present);
    }
    assert(tick(&state, LIMIT_MS, false, false, false, false).doorbell_confirmed);
    assert(!tick(&state, LIMIT_MS + HOP_MS, false, false, false, false).doorbell_confirmed);
}

static void fire_immediately_cancels_a_doorbell_candidate(void) {
    const uint8_t cuts[] = {30, 240}, hits[] = {1, 3};
    const uint8_t scores[][3] = {
        {0, 240, 16}, {0, 240, 16}, {0, 240, 16},
        {30, 0, 226}, {29, 0, 227}, {0, 0, 255},
    };
    ha_alert_timing_t state = {0};
    ha_presence_t history = {0};
    ha_episode_t fire = {0};
    for (unsigned i = 0; i < sizeof(scores) / sizeof(scores[0]); ++i) {
        bool present[2];
        ha_presence_update(&history, scores[i], cuts, hits, 1, false, present);
        const int64_t now = i * HOP_MS;
        ha_timed_alerts_t timed = tick(&state, now, history.votes[0] & 1u,
                                      history.votes[1] & 1u, present[0], present[1]);
        assert(present[1] == (i == 2));
        assert(timed.fire_present == (i == 3));
        assert(!timed.doorbell_confirmed);
        assert(ha_episode_update(&fire, timed.fire_present, now, 10000, 30000, 10) == (i == 3));
    }
}

static void long_and_repeating_sounds_need_fire_votes(void) {
    ha_alert_timing_t state = {0};
    for (int ms = 0; ms <= LIMIT_MS; ms += HOP_MS) {
        ha_timed_alerts_t timed = tick(&state, ms, false, true, false, ms >= 1000);
        assert(!timed.fire_present && !timed.doorbell_confirmed);
    }
    tick(&state, LIMIT_MS + HOP_MS, false, false, false, false);
    assert(!tick(&state, LIMIT_MS + 2*HOP_MS, false, false, false, false).doorbell_confirmed);

    for (int ms = 0; ms <= LIMIT_MS; ms += HOP_MS) {
        const bool fire = ms == 0 || ms == LIMIT_MS;
        ha_timed_alerts_t timed = tick(&state, ms, fire, !fire, false, ms >= 1500 && !fire);
        assert(timed.fire_present == (ms == LIMIT_MS));
        assert(!timed.doorbell_confirmed);
    }

    state = (ha_alert_timing_t){0};
    enum { PERIOD_MS = 8500 };
    for (int ms = 0; ms <= 2 * PERIOD_MS; ms += HOP_MS) {
        const bool fire = ms % PERIOD_MS == 0;
        ha_timed_alerts_t timed = tick(&state, ms, fire, false, false, false);
        assert(timed.fire_present == (ms == 2 * PERIOD_MS));
        assert(!timed.doorbell_confirmed);
    }
}

static void delivery_retries_without_scores_and_notifies_once(void) {
    ha_doorbell_delivery_t delivery = {0};
    ha_episode_t episode = {0};
    assert(ha_doorbell_delivery_update(&delivery, &episode, true, LIMIT_MS, 5000, 120000));
    assert(delivery.pending);
    // Simulate a full queue, then silence, then successful queuing.
    assert(!ha_doorbell_delivery_update(&delivery, &episode, false, LIMIT_MS + 500, 5000, 120000));
    assert(delivery.pending);
    delivery.pending = false;
    assert(!ha_doorbell_delivery_update(&delivery, &episode, false, LIMIT_MS + 1000, 5000, 120000));
    assert(!delivery.pending);
    assert(!ha_doorbell_delivery_update(&delivery, &episode, true, LIMIT_MS + 1500, 5000, 120000));
    assert(!delivery.pending);
}

int main(void) {
    short_bell_confirms_after_sound_ends();
    ambiguous_bell_stays_latched_during_silence();
    fire_immediately_cancels_a_doorbell_candidate();
    long_and_repeating_sounds_need_fire_votes();
    delivery_retries_without_scores_and_notifies_once();
    puts("HA_ALERT_TIMING_HOST_TESTS_PASS");
}
