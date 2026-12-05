/* Host-side check for main/ramp.h. Build:
 *   cc -I main test/ramp_test.c -lm -o /tmp/ramp_test && /tmp/ramp_test
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "ramp.h"

/* Simulate one move the way motion_task() does it and check the profile. */
static void run(float dist, float vmax, float accel, float dt)
{
    float v = 0, pos = 0;
    float prev_v = 0;
    int ticks = 0;
    const float HZ_MAX = 25000, HZ_MIN = 5;

    while (fabsf(dist - pos) > 0.5f) {
        float rem = dist - pos;
        v = ramp_update(v, accel, vmax, rem, dt, HZ_MAX, HZ_MIN);
        assert(v - prev_v <= accel * dt + 1.0f);              /* accel limit held */
        assert(v <= HZ_MAX + 1.0f);                           /* speed ceiling held */
        pos += (dist > pos ? v : -v) * dt;
        assert((dist - pos) * rem >= -1e-3f);                 /* never passed it */
        prev_v = v;
        if (++ticks > 1000000) { printf("FAIL: never reached target\n"); assert(0); }
    }
    /* Stops on target to within a fraction of a microstep; no overshoot. */
    assert(fabsf(pos - dist) <= 1.0f);
    printf("dist %7.0f vmax %6.0f accel %6.0f -> %6d ticks, end err %+.2f\n",
           dist, vmax, accel, ticks, pos - dist);
}

int main(void)
{
    run(3200, 4000, 20000, 0.001f);   /* one full turn at 1/16 */
    run(50, 4000, 20000, 0.001f);     /* shorter than the accel ramp */
    run(1, 4000, 20000, 0.001f);      /* single microstep */
    run(-3200, 8000, 50000, 0.001f);  /* backwards, faster */
    run(200000, 25000, 100000, 0.001f);
    run(3200, 4000, 20000, 0.015f);   /* worst-case loop jitter */
    printf("ramp OK\n");
    return 0;
}
