#pragma once
#include <math.h>

/*
 * Trapezoidal speed ramp, pure math so the host test can drive it without hardware.
 *
 * v      current speed, microsteps/s
 * accel  acceleration, microsteps/s^2
 * vmax   commanded cruise speed, microsteps/s
 * rem    signed distance left to target, microsteps
 * dt     time since last update, s
 *
 * Returns the speed for this tick. Never exceeds sqrt(2*accel*rem), which is the
 * fastest you may go and still decelerate to zero exactly on target.
 */
static inline float ramp_update(float v, float accel, float vmax, float rem, float dt,
                                float hz_max, float hz_min)
{
    float vcap  = sqrtf(2.0f * accel * fabsf(rem));
    float vgoal = fminf(vmax, vcap);          /* vcap wins near the target */

    if (v < vgoal) v = fminf(v + accel * dt, vgoal);
    else           v = fmaxf(v - accel * dt, vgoal);

    if (v > hz_max) v = hz_max;
    /* Never run far enough in one tick to pass the target: kills overshoot. */
    if (v * dt > fabsf(rem)) v = fabsf(rem) / dt;
    /* LEDC cannot go below ~4.8 Hz at 14-bit resolution; keep the pin alive there. */
    if (v > 0.0f && v < hz_min) v = hz_min;
    return v;
}
