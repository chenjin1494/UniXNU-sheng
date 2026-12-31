#ifndef SHENG_TOUCH_DOZE_H
#define SHENG_TOUCH_DOZE_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

/* Default idle time before asking NT36532E to enter low-power doze scan (ms).
 * 8 s avoids dropping into low-rate doze during short reading/browsing pauses while still saving power when idle. */
#define TOUCH_DOZE_DEFAULT_MS 8000u

struct touch_doze_state {
    uint64_t last_contact;
    uint64_t last_wake;
    bool asked;
};

static inline void touch_doze_contact(struct touch_doze_state *state, uint64_t now)
{
    state->last_contact = now;
    state->asked = false;
}

/* True when the controller should switch back to active high-response mode (cmd 0x01=1, 0x0f=1):
 * screen/lid is not resting, active scan is desired, and the last applied response mode is not active (1). */
static inline bool touch_doze_needs_active_sync(bool resting, int applied_response, bool want_active)
{
    return !resting && want_active && applied_response != 1;
}

enum touch_doze_action {TouchDozeNone, TouchDozeAttempt, TouchDozeWake};

static inline enum touch_doze_action touch_doze_wake(struct touch_doze_state *state, uint64_t now,
                                                      uint64_t doze_after, bool scripted_down)
{
    if (now - state->last_wake >= doze_after) touch_doze_contact(state, now);
    state->last_wake = now;
    if (state->asked) return TouchDozeWake;
    if (!scripted_down && now - state->last_contact >= doze_after) return TouchDozeAttempt;
    return TouchDozeNone;
}

static inline void touch_doze_result(struct touch_doze_state *state, uint64_t now, bool success)
{
    if (success) state->asked = true;
    else state->last_contact = now;
}

#endif
