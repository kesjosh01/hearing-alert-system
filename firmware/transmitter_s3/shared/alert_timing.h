#pragma once

#include "detection.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int64_t start_ms;
    int64_t last_evidence_ms;
    int64_t last_run_start_ms;
    int64_t last_period_ms;
    int64_t last_fire_ms;
    bool tracking;
    bool previous_evidence;
    bool interrupted;
    bool regular_repetition;
    bool fire_seen;
    bool fire_resolved;
    bool doorbell_seen;
} ha_alert_timing_t;

typedef struct {
    bool fire_present;
    bool doorbell_confirmed;
} ha_timed_alerts_t;

typedef struct {
    bool pending;
    int64_t confirmed_ms;
} ha_doorbell_delivery_t;

// Votes are the newest qualifying classifier windows. Presence is the
// existing class-specific multi-window decision.
ha_timed_alerts_t ha_alert_timing_update(ha_alert_timing_t *timing, int64_t now_ms,
                                        unsigned doorbell_limit_ms, unsigned hop_ms,
                                        bool fire_vote, bool doorbell_vote,
                                        bool fire_present, bool doorbell_present);

// Returns true once for a new local indication. Pending remains true after a
// queue rejection, so a confirmed event can still be sent during silence.
bool ha_doorbell_delivery_update(ha_doorbell_delivery_t *delivery, ha_episode_t *episode,
                                 bool confirmed, int64_t now_ms, unsigned rearm_ms,
                                 unsigned retry_ttl_ms);

#ifdef __cplusplus
}
#endif
