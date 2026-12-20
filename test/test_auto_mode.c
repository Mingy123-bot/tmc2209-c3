/*
 * Host check for the BOOT-button auto mode: runs the real main.c against
 * fake GPIO/LEDC/FreeRTOS stubs and replays the host/example.py sequence.
 *
 *   cc -pthread -Itest/stubs -Imain test/test_auto_mode.c -lm -o /tmp/test_auto && /tmp/test_auto
 */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/task.h"

/* ---- fake peripherals -------------------------------------------------- */
static int gpio_level[16];
static uint32_t ledc_hz;

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    for (int i = 0; i < 16; i++)
        if (cfg->pin_bit_mask & (1ULL << i))
            gpio_level[i] = (cfg->mode == GPIO_MODE_INPUT && cfg->pull_up_en) ? 1 : 0;
    return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level) { gpio_level[pin] = (int)level; return ESP_OK; }
int gpio_get_level(gpio_num_t pin) { return gpio_level[pin]; }

esp_err_t ledc_timer_config(const ledc_timer_config_t *c) { ledc_hz = c->freq_hz; return ESP_OK; }
esp_err_t ledc_channel_config(const ledc_channel_config_t *c) { (void)c; return ESP_OK; }
esp_err_t ledc_set_freq(ledc_mode_t m, ledc_timer_t t, uint32_t hz)
{ (void)m; (void)t; ledc_hz = hz; return ESP_OK; }
esp_err_t ledc_set_duty(ledc_mode_t m, ledc_channel_t c, uint32_t d)
{ (void)m; (void)c; (void)d; return ESP_OK; }
esp_err_t ledc_update_duty(ledc_mode_t m, ledc_channel_t c) { (void)m; (void)c; return ESP_OK; }

/* FreeRTOS tasks -> threads, 1 tick = 1 ms of real time */
static void *tramp(void *p) { ((void (*)(void *))p)(NULL); return NULL; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack,
                       void *arg, int prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)out;
    pthread_t th;
    pthread_create(&th, NULL, tramp, (void *)fn);
    pthread_detach(th);
    return 1;
}
void vTaskDelay(TickType_t ticks) { usleep((useconds_t)ticks * 1000); }

int64_t esp_timer_get_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* ---- the firmware under test ------------------------------------------ */
#include <stdio.h>
#define getchar() (-1)                 /* console task idles; we call handle() directly */
#include "../main/main.c"
#undef getchar

static void press_boot(void)
{
    gpio_level[PIN_BOOT] = 0; usleep(80000);
    gpio_level[PIN_BOOT] = 1; usleep(80000);
}

int main(void)
{
    app_main();
    usleep(150000);
    assert(!auto_mode);
    assert(!en && pos == 0 && target == 0);

    press_boot();
    assert(auto_mode);
    assert(en);                                   /* auto task energises the driver */

    handle("G123");                               /* console is locked out in auto mode */
    assert(target != 123);

    /* Record the arrival stream until enough of the cycle is covered. The
     * second press below lands mid-run, so align on the first 1000. */
    int arrivals[64];
    int64_t when[64];
    int n = 0, last = pos, saw_5000 = 0;
    int64_t end = esp_timer_get_time() + 12000000;

    while (n < 48 && esp_timer_get_time() < end) {
        usleep(2000);
        if (vmax == 5000) saw_5000 = 1;
        if (!moving && pos != last) {
            arrivals[n] = pos;
            when[n] = esp_timer_get_time();
            n++;
            last = pos;
        }
    }
    assert(n == 48);

    int k = 0;
    while (k < 20 && arrivals[k] != 1000) k++;
    assert(k < 20);                               /* reached the 1000-phase */

    /* 3 x (1000, 0.1 s, 0 at 5000) */
    for (int i = 0; i < 3; i++) {
        assert(arrivals[k + 2 * i] == 1000);
        assert(arrivals[k + 2 * i + 1] == 0);
        assert(when[k + 2 * i + 1] - when[k + 2 * i] >= 100000);
    }
    /* 7 x (500, 0) at 15000 */
    for (int i = 0; i < 14; i++)
        assert(arrivals[k + 6 + i] == ((i % 2) ? 0 : 500));
    /* and it repeats */
    for (int i = 0; i < 3; i++) {
        assert(arrivals[k + 20 + 2 * i] == 1000);
        assert(arrivals[k + 20 + 2 * i + 1] == 0);
    }
    assert(saw_5000);                             /* the 5000 slow-return leg ran */
    assert(accel == 80000.0f);

    press_boot();
    usleep(150000);
    assert(!auto_mode);
    assert(!moving && target == pos);             /* stops where it is */

    handle("G123");                               /* console commands work again */
    assert(target == 123);
    usleep(50000);
    assert(!en || pos >= 0);

    printf("auto mode OK: BOOT toggles console <-> example.py sequence\n");
    return 0;
}
