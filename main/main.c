/*
 * TMC2209 (standalone, no-UART module) step/dir driver for ESP32-C3.
 *
 * STEP is a LEDC PWM output at 50% duty: the driver's step rate is the PWM
 * frequency, so the CPU never bit-bangs pulses. DIR/EN are plain GPIOs.
 * Motion is a trapezoid ramp run from a 1 kHz task; the ramp math lives in
 * ramp.h so test/ramp_test.c can check it on a PC.
 *
 * Console: USB Serial/JTAG (the C3's native USB port). Type `H` for commands.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#include "ramp.h"

/* ---- wiring (see WIRING.md) ------------------------------------------- */
#define PIN_STEP  GPIO_NUM_3
#define PIN_DIR   GPIO_NUM_4
#define PIN_EN    GPIO_NUM_5   /* active LOW */
#define PIN_BOOT  GPIO_NUM_9   /* BOOT button (active LOW): console <-> auto mode */

#define FULL_STEPS 200         /* 1.8 deg motor */
#define MICROSTEPS 16          /* must match MS1/MS2 strapping on the driver */

#define MAX_HZ   100000.0f     /* microsteps/s ceiling; the motor is the limit, not us */
#define MIN_HZ   5.0f          /* LEDC floor at 14-bit resolution */

#define SWEEP    3200          /* ping-pong test travel: one turn at 1/16 */

#define STEP_TIMER LEDC_TIMER_0
#define STEP_CH    LEDC_CHANNEL_0

/* ---- state ------------------------------------------------------------ */
static float    vmax     = 2000.0f;   /* microsteps/s   (S) */
static float    accel    = 20000.0f;  /* microsteps/s^2 (A) */
static int32_t  target;               /* absolute, microsteps */
static int32_t  pos;                  /* reportable position */
static float    pos_f;                /* exact commanded position */
static float    vel;                  /* current ramp speed, for status */
static int8_t   dir_lvl;              /* DIR pin level */
static bool     en;                   /* driver enabled */
static volatile bool demo;            /* T1: ping-pong between 0 and SWEEP */
static volatile bool sweep;           /* W1: speed sweep to find the top speed */
static float    sweep_t;              /* seconds since last sweep bump */
static volatile int8_t jog;          /* J1 / J-1: spin this way forever */
static volatile bool auto_mode;      /* BOOT toggles this: run host/example.py in-firmware */
static volatile bool moving;

/* ---- step pulse generator --------------------------------------------- */
static uint8_t res_bits;              /* current LEDC resolution */
static bool    pulses_on;

static void step_off(void)
{
    if (!pulses_on) return;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, STEP_CH, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, STEP_CH);
    pulses_on = false;
}

static void step_hz(uint32_t hz)
{
    if (!hz) { step_off(); return; }

    /* Highest resolution whose top frequency still covers hz (LEDC max is
     * 80 MHz / 2^bits; low bits give speed, high bits give slow speeds). */
    uint8_t bits = 14;
    while (bits > 1 && (80000000u >> bits) < hz) bits--;

    if (bits != res_bits) {
        ledc_timer_config_t t = {
            .speed_mode      = LEDC_LOW_SPEED_MODE,
            .duty_resolution = bits,
            .timer_num       = STEP_TIMER,
            .freq_hz         = hz,
            .clk_cfg         = LEDC_AUTO_CLK,
        };
        ESP_ERROR_CHECK(ledc_timer_config(&t));
        res_bits = bits;
    } else {
        ledc_set_freq(LEDC_LOW_SPEED_MODE, STEP_TIMER, hz);
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, STEP_CH, 1u << (bits - 1));  /* 50% */
    ledc_update_duty(LEDC_LOW_SPEED_MODE, STEP_CH);
    pulses_on = true;
}

static void driver_enable(bool on)
{
    if (!on) { target = pos; step_off(); vel = 0; moving = false; demo = false; sweep = false; jog = 0; }
    en = on;
    gpio_set_level(PIN_EN, on ? 0 : 1);   /* EN is active LOW */
}

/* ---- motion ----------------------------------------------------------- */
static void motion_task(void *arg)
{
    (void)arg;
    int64_t last = esp_timer_get_time();
    float v = 0;

    for (;;) {
        vTaskDelay(1);                     /* 1 tick = 1 ms (CONFIG_FREERTOS_HZ=1000) */
        int64_t now = esp_timer_get_time();
        float dt = (float)(now - last) * 1e-6f;
        last = now;
        if (!en) continue;

        if (sweep) {                       /* +40 %/s until it stalls; note the rpm */
            sweep_t += dt;
            if (sweep_t >= 1.0f) {
                sweep_t = 0.0f;
                vmax = fminf(vmax * 1.4f, MAX_HZ);
                printf("sweep %6.0f us/s = %5.1f rpm\n", (double)vel,
                       (double)vel * 60.0 / (FULL_STEPS * MICROSTEPS));
                fflush(stdout);
            }
        }

        int32_t tgt = target;              /* single 32-bit read, safe to race */
        float rem = (float)tgt - pos_f;

        if (fabsf(rem) < 0.5f) {
            step_off();
            moving = false;
            vel = 0.0f;
            v = 0.0f;
            pos_f = (float)tgt;
            pos = tgt;
            if (demo) target = (tgt >= SWEEP) ? 0 : SWEEP;  /* keep sweeping */
            if (sweep) target = pos + 100000000;            /* keep running */
            if (jog) {
                if (pos > 1000000000 || pos < -1000000000) {   /* int32 headroom */
                    pos = 0; pos_f = 0.0f;                     /* no absolute ref while jogging */
                }
                target = pos + jog * 100000000;
            }
            continue;
        }
        moving = true;

        int lvl = rem > 0.0f;
        if (lvl != dir_lvl) {              /* only ever flip direction at rest */
            step_off();
            v = 0.0f;
            dir_lvl = (int8_t)lvl;
            gpio_set_level(PIN_DIR, lvl);
            esp_rom_delay_us(10);          /* DIR setup before first STEP */
        }

        v = ramp_update(v, accel, vmax, rem, dt, MAX_HZ, MIN_HZ);
        step_hz((uint32_t)v);
        pos_f += (rem > 0.0f ? v : -v) * dt;
        vel = v;
        pos = (int32_t)pos_f;
    }
}

/* ---- auto mode: the sequence in host/example.py, keep them in sync ----- */
static void goto_pos(int32_t p)
{
    if (!auto_mode) return;
    target = p;
    while (auto_mode && (pos != p || moving)) vTaskDelay(pdMS_TO_TICKS(20));
}

static void auto_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!auto_mode) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }

        driver_enable(true);
        vmax = 15000;
        accel = 80000;

        for (int i = 0; i < 7 && auto_mode; i++) { goto_pos(500); goto_pos(0); }
        for (int i = 0; i < 3 && auto_mode; i++) {
            goto_pos(1000);
            vTaskDelay(pdMS_TO_TICKS(100));
            vmax = 5000;
            goto_pos(0);
            vmax = 15000;
        }
    }
}

/* BOOT button: debounced falling edge flips console <-> auto. GPIO9 is the
 * C3's strapping pin; holding it through reset still enters download mode as
 * usual, we only read it at runtime. */
static void boot_btn_task(void *arg)
{
    (void)arg;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BOOT,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    int prev = 1;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10));
        int now = gpio_get_level(PIN_BOOT);
        if (prev && !now) {
            vTaskDelay(pdMS_TO_TICKS(30));            /* debounce */
            if (gpio_get_level(PIN_BOOT) == 0) {
                auto_mode = !auto_mode;
                if (auto_mode) {
                    demo = false; sweep = false; jog = 0;
                    printf("auto mode ON (example.py sequence) - press BOOT for console\n");
                } else {
                    target = pos; step_off(); vel = 0; moving = false;
                    printf("auto mode OFF (console)\n");
                }
                fflush(stdout);
                while (gpio_get_level(PIN_BOOT) == 0) vTaskDelay(pdMS_TO_TICKS(10));
            }
        }
        prev = gpio_get_level(PIN_BOOT);
    }
}

/* ---- console ---------------------------------------------------------- */
static const char HELP[] =
    "steps/rev = %d (200 x %d microsteps)\n"
    "E0/E1        disable / enable driver\n"
    "D0/D1        set direction (only while stopped)\n"
    "S<us/s>      speed        e.g. S3000\n"
    "A<us/s2>     acceleration e.g. A20000\n"
    "M<steps>     relative move (signed)\n"
    "G<steps>     absolute move\n"
    "X            stop now (no ramp)\n"
    "T0/T1        stop / start ping-pong test (needs E1)\n"
    "W0/W1        stop / start speed sweep, prints rpm as it climbs\n"
    "J1 / J-1     spin one way forever at the S speed; J0 to stop\n"
    "Z            zero position\n"
    "P            print status\n"
    "H            this help\n"
    "BOOT button  toggle console <-> auto mode (runs host/example.py)\n";

static void status(void)
{
    printf("pos %ld (%.3f rev)  %s  dir %d  en %d  v %.0f/%.0f us/s  a %.0f\n",
           (long)pos, (double)pos / (FULL_STEPS * MICROSTEPS),
           moving ? "MOVING" : "idle", dir_lvl, en, (double)vel, (double)vmax,
           (double)accel);
    fflush(stdout);
}

/* "G" with no number parses as 0 and silently sends the motor home. Refuse it. */
static int has_num(const char *l)
{
    return isdigit((unsigned char)l[1]) || l[1] == '-' || l[1] == '+' || l[1] == '.';
}

static void handle(char *line)
{
    float arg = strtof(line + 1, NULL);
    char cmd = (char)toupper((unsigned char)line[0]);

    if (auto_mode && strchr("MGSAJXTWEDZ", cmd)) {
        printf("auto mode active - press BOOT to return to console\n");
        fflush(stdout);
        return;
    }
    if (strchr("MGSA", cmd) && !has_num(line)) {
        printf("usage: %c<number>\n", cmd);
        fflush(stdout);
        return;
    }
    if (strchr("MGJXTW", cmd)) jog = 0;    /* any new move cancels the jog */

    switch (cmd) {
    case 'E': driver_enable(arg != 0); break;
    case 'D':
        if (!moving) {
            dir_lvl = (int8_t)(arg != 0);
            gpio_set_level(PIN_DIR, dir_lvl);
        }
        break;
    case 'S':
        if (arg >= MIN_HZ) vmax = fminf(arg, MAX_HZ);
        else printf("speed must be >= %.0f us/s\n", (double)MIN_HZ);
        break;
    case 'A':
        if (arg >= 100.0f) accel = arg;
        else printf("accel must be >= 100 us/s2\n");
        break;
    case 'M': target = pos + (int32_t)arg; break;
    case 'G': target = (int32_t)arg; break;
    case 'J':
        jog = arg > 0 ? 1 : (arg < 0 ? -1 : 0);
        if (jog) { target = pos + jog * 100000000; }
        else { target = pos; step_off(); vel = 0; moving = false; }
        break;
    case 'X':
        /* ponytail: instant stop, may lose steps at speed; use M with a
         * near target if you need a ramped stop. */
        target = pos;
        step_off();
        vel = 0;
        moving = false;
        demo = false;
        sweep = false;
        break;
    case 'W':
        sweep = (arg != 0);
        if (sweep) { vmax = 500; accel = 400000; sweep_t = 0; target = pos + 100000000; }
        else { target = pos; step_off(); vel = 0; moving = false; }
        break;
    case 'T':
        demo = (arg != 0);
        if (!demo) { target = pos; step_off(); vel = 0; moving = false; }
        break;
    case 'Z':
        if (!moving) { pos = 0; pos_f = 0; target = 0; }
        break;
    case 'P': status(); return;
    case 'H': case '?': printf(HELP, FULL_STEPS * MICROSTEPS, MICROSTEPS); break;
    case '\0': return;
    default: printf("? %c\n", line[0]); break;
    }
    printf("ok\n");
    fflush(stdout);
}

static void console_task(void *arg)
{
    (void)arg;
    char line[48];
    size_t n = 0;

    for (;;) {
        int c = getchar();
        if (c < 0) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (c == '\r' || c == '\n') {
            if (n) { line[n] = '\0'; putchar('\n'); fflush(stdout); handle(line); n = 0; }
            continue;
        }
        if (c == 8 || c == 127) {
            if (n) { n--; fputs("\b \b", stdout); fflush(stdout); }
            continue;
        }
        if (c >= 32 && n < sizeof(line) - 1) {
            line[n++] = (char)c;
            putchar(c);
            fflush(stdout);
        }
    }
}

/* ---- setup ------------------------------------------------------------ */
void app_main(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_DIR) | (1ULL << PIN_EN),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(PIN_EN, 1);            /* disabled until E1 */
    gpio_set_level(PIN_DIR, 0);

    ledc_timer_config_t t = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = 14,
        .timer_num       = STEP_TIMER,
        .freq_hz         = 1000,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t ch = {
        .gpio_num   = PIN_STEP,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = STEP_CH,
        .timer_sel  = STEP_TIMER,
        .duty       = 0,
        .hpoint     = 0,
        .intr_type  = LEDC_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch));
    res_bits = 14;

    xTaskCreate(motion_task, "motion", 3072, NULL, 10, NULL);
    xTaskCreate(console_task, "console", 4096, NULL, 5, NULL);
    xTaskCreate(auto_task, "auto", 3072, NULL, 4, NULL);
    xTaskCreate(boot_btn_task, "boot", 2048, NULL, 6, NULL);

    printf("\ntmc2209-c3: STEP=GPIO%d DIR=GPIO%d EN=GPIO%d (active low)\n"
           "motor disabled at boot -> send E1, then M<steps>. H = help\n",
           PIN_STEP, PIN_DIR, PIN_EN);
    fflush(stdout);
}
