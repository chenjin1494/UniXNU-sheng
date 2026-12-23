/* Host regression tests for TouchRetry.h. */
#include <assert.h>
#include <stdio.h>
#include "../TouchRetry.h"

int main(void)
{
    struct touch_retry r;
    touch_retry_init(&r, 3, 200);
    assert(!r.pending && r.attempts == 0);
    assert(touch_retry_schedule(&r) == 200 && r.pending && r.attempts == 1);
    assert(touch_retry_schedule(&r) == 400 && r.pending && r.attempts == 2);
    assert(touch_retry_schedule(&r) == 800 && r.pending && r.attempts == 3);
    assert(touch_retry_schedule(&r) == 0 && !r.pending && r.attempts == 3);

    touch_retry_reset(&r);
    assert(!r.pending && r.attempts == 0);
    assert(touch_retry_schedule(&r) == 200 && r.pending);

    touch_retry_init(&r, 3, 0);
    assert(touch_retry_schedule(&r) == 0 && !r.pending);

    assert(touch_init_step_retryable(2, -110));
    assert(!touch_init_step_retryable(2, -12));
    assert(touch_init_step_retryable(7, -5));
    assert(touch_init_step_retryable(9, -110));
    assert(touch_init_step_retryable(10, -1));
    assert(!touch_init_step_retryable(1, -12));
    assert(!touch_init_step_retryable(4, -12));
    assert(!touch_init_step_retryable(8, -2));
    assert(!touch_init_step_retryable(11, -6));
    assert(!touch_init_step_retryable(43, -12));

    puts("PASS touch retry: backoff, reset, exhaustion, and step classification");
    return 0;
}
