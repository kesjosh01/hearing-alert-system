#include "alert_timing.h"

ha_timed_alerts_t ha_alert_timing_update(ha_alert_timing_t *t, int64_t now_ms,
                                        unsigned limit_ms, unsigned hop_ms,
                                        bool fire_vote, bool doorbell_vote,
                                        bool fire_present, bool doorbell_present) {
    ha_timed_alerts_t result = {.fire_present = fire_present};
    const bool evidence = fire_vote || doorbell_vote;
    if (!t->tracking) {
        if (!evidence && !fire_present)
            return result;
        t->tracking = true;
        t->start_ms = now_ms;
        t->last_run_start_ms = now_ms;
        t->last_evidence_ms = now_ms;
        t->previous_evidence = evidence;
    }

    if (evidence) {
        if (!t->previous_evidence) {
            const int64_t period_ms = now_ms - t->last_run_start_ms;
            const int64_t change_ms = period_ms - t->last_period_ms;
            t->regular_repetition = t->last_period_ms > 0 && change_ms >= -(int64_t)hop_ms &&
                                    change_ms <= (int64_t)hop_ms;
            t->last_period_ms = period_ms;
            t->last_run_start_ms = now_ms;
        }
        t->last_evidence_ms = now_ms;
    } else {
        t->interrupted = true;
    }
    t->previous_evidence = evidence;

    const bool past_limit = now_ms - t->start_ms >= limit_ms;
    // Repetition alone cannot promote a sound. Demand a fresh fire vote
    // and another fire vote in the same tracked event, even on the slow path.
    if (past_limit && fire_vote && t->fire_seen && now_ms - t->last_fire_ms <= limit_ms &&
        (!t->interrupted || t->regular_repetition))
        result.fire_present = true;
    if (fire_vote) {
        t->fire_seen = true;
        t->last_fire_ms = now_ms;
    }
    if (result.fire_present) {
        t->fire_resolved = true;
        t->doorbell_seen = false;
    }
    if (doorbell_present && !t->fire_resolved)
        t->doorbell_seen = true;

    const bool ended = now_ms - t->last_evidence_ms >= 2 * (int64_t)hop_ms;
    // Keep an unconfirmed fire candidate through the expected next burst.
    // A confirmed doorbell candidate is still resolved at the normal limit.
    const bool waiting_for_repeat = !t->doorbell_seen && t->last_period_ms > 0 &&
                                    t->last_period_ms <= limit_ms &&
                                    now_ms - t->last_run_start_ms <= t->last_period_ms + hop_ms;
    if (ended && (t->fire_resolved || !t->fire_seen || (past_limit && !waiting_for_repeat))) {
        const bool short_event = t->last_evidence_ms - t->start_ms < limit_ms;
        result.doorbell_confirmed = !t->fire_resolved && t->doorbell_seen && short_event;
        *t = (ha_alert_timing_t){0};
    }
    return result;
}

bool ha_doorbell_delivery_update(ha_doorbell_delivery_t *delivery, ha_episode_t *episode,
                                 bool confirmed, int64_t now_ms, unsigned rearm_ms,
                                 unsigned retry_ttl_ms) {
    if (delivery->pending && now_ms - delivery->confirmed_ms >= retry_ttl_ms)
        delivery->pending = false;
    if (!ha_episode_update(episode, confirmed && !delivery->pending, now_ms, rearm_ms, 0, 1))
        return false;
    delivery->pending = true;
    delivery->confirmed_ms = now_ms;
    return true;
}
