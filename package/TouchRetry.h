/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bounded exponential retry state for transient touchscreen bring-up and wake recovery. Pure C, host-tested. */
#ifndef SHENG_TOUCH_RETRY_H
#define SHENG_TOUCH_RETRY_H
#include <stdint.h>

struct touch_retry {
    uint32_t attempts;
    uint32_t max_attempts;
    uint32_t base_ms;
    uint32_t pending;
};

static inline void touch_retry_init(struct touch_retry *r, uint32_t max_attempts, uint32_t base_ms)
{
    r->attempts = 0;
    r->max_attempts = max_attempts;
    r->base_ms = base_ms;
    r->pending = 0;
}

static inline void touch_retry_reset(struct touch_retry *r)
{
    r->attempts = 0;
    r->pending = 0;
}

/* Returns the backoff delay in ms for the next retry, or 0 once attempts are exhausted. */
static inline uint32_t touch_retry_schedule(struct touch_retry *r)
{
    if (r->attempts >= r->max_attempts || !r->base_ms) {
        r->pending = 0;
        return 0;
    }
    uint32_t shift = r->attempts < 10u ? r->attempts : 10u;
    uint32_t delay = r->base_ms << shift;
    r->attempts++;
    r->pending = 1;
    return delay;
}

static inline int touch_init_step_retryable(unsigned step, int code)
{
    /* Clock wait timeout (step 2, -110), chip identification (step 7),
     * firmware download (step 9), and scan start (step 10) can transiently fail. */
    if (step == 2u) return code == -110;
    return step == 7u || step == 9u || step == 10u;
}

#endif
