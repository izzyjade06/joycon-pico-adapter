// Core 0: Bluepad32 platform. Connects Joy-Cons over Bluetooth and translates their reports
// into Switch 1 Joy-Con state for the USB side (see PROTOCOL-NOTES.md for every offset used).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <btstack_run_loop.h>
#include <pico/bootrom.h>
#include <pico/cyw43_arch.h>
#include <pico/stdlib.h>
#include <uni.h>

#include "bt_side.h"
#include "parser/uni_hid_parser_switch.h"
#include "parser/uni_hid_parser_switch2.h"
#include "rumble.h"
#include "sdkconfig.h"
#include "shared.h"

#ifndef CONFIG_BLUEPAD32_PLATFORM_CUSTOM
#error "Pico W must use BLUEPAD32_PLATFORM_CUSTOM"
#endif

#define C_BUTTON_AS_CAPTURE 1   // Joy-Con 2's C button has no Switch 1 equivalent; send it as Capture
#define STICK_CENTRE_SAMPLES 16  // learn each stick's resting point from the first reports
#define STICK_SPAN 1200          // Joy-Con 2 travel is ~1250 from rest (joycon2android measurements)
#define SWITCH1_GYRO_PER_DPS (13371.0f / 936.0f)  // what our fake factory IMU calibration tells the PC
#define RUMBLE_TIMEOUT_MS 200

typedef struct {
    int slot;  // Bluepad32 device index, -1 = none
    int centre_n;
    int32_t sum_x, sum_y;
    int16_t shift_x, shift_y;
    uint32_t ts0, ms0;
    bool scale_known;
    float gyro_ratio;
    uint32_t rumble_seen, leds_seen;
    bool rumbling;
    uint16_t last_mv;
    bool simulated;
    uint8_t imu_resends;
} bt_side_t;

static bt_side_t bt[2];
static btstack_timer_source_t g_timer;
static bool g_rumble_mirror = true;  // see merge_bands()

// Switch 1 Joy-Cons: factory calibration read by Bluepad32 during setup, kept until the Joy-Con is ready.
static struct {
    bool stick_ok, imu_ok;
    uint8_t stick[9];
    uint8_t imu[24];
} pending_cal[2];

// Joy-Con 2: product ID. Switch 1 Joy-Con: Bluepad32's controller type (set from its device info).
static int side_of(const uni_hid_device_t* d) {
    switch (d->product_id) {
        case UNI_SW2_JOYCON_L_PID:
            return SIDE_LEFT;
        case UNI_SW2_JOYCON_R_PID:
            return SIDE_RIGHT;
    }
    if (d->controller_type == CONTROLLER_TYPE_SwitchJoyConLeft)
        return SIDE_LEFT;
    if (d->controller_type == CONTROLLER_TYPE_SwitchJoyConRight)
        return SIDE_RIGHT;
    return -1;
}

static int generation_of(const uni_hid_device_t* d) {
    return uni_hid_parser_switch2_is_device(d) ? 2 : 1;
}

static bool is_our_device(int s, const uni_hid_device_t* d) {
    return s >= 0 && bt[s].slot >= 0 && bt[s].slot == uni_hid_device_get_idx_for_instance(d);
}

static const char* side_name(int s) {
    return s == SIDE_LEFT ? "left" : "right";
}

static uint16_t u16le(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static int16_t s16le(const uint8_t* p) {
    return (int16_t)u16le(p);
}
static uint32_t u32le(const uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int16_t clamp16(float v) {
    if (v > 32767.0f)
        return 32767;
    if (v < -32768.0f)
        return -32768;
    return (int16_t)lroundf(v);
}

static uint8_t battery_level(uint16_t mv, uint8_t byte3) {
    // joycon2android: the report's voltage reads ~0.6 V below the cell; ~3.60 V shows 100%, ~3.30 V 75%.
    if (mv > 2500 && mv < 4500) {
        if (mv >= 3450)
            return 8;
        if (mv >= 3250)
            return 6;
        if (mv >= 3100)
            return 4;
        if (mv >= 2950)
            return 2;
        return 0;
    }
    if (byte3 <= 100)  // Bluepad32's reading: a percentage
        return byte3 >= 75 ? 8 : byte3 >= 50 ? 6 : byte3 >= 25 ? 4 : byte3 >= 10 ? 2 : 0;
    return 8;
}

static void set_default_side(side_t* p) {
    p->btn[0] = p->btn[1] = p->btn[2] = 0;
    uint16_t c = 2048;
    p->stick[0] = c & 0xFF;
    p->stick[1] = (uint8_t)(((c >> 8) & 0x0F) | ((c & 0x0F) << 4));
    p->stick[2] = (uint8_t)(c >> 4);
    memset(p->imu, 0, sizeof p->imu);
    p->imu[2] = 4096;  // resting: 1 g
    p->battery = 8;
    p->stick_cal[0] = p->stick_cal[1] = 2048;
    for (int i = 2; i < 6; i++)
        p->stick_cal[i] = STICK_SPAN;
}

// ---- Joy-Con 2 input reports ---------------------------------------------

void uni_hid_parser_switch2_raw_notify_hook(uni_hid_device_t* d, uint8_t kind, const uint8_t* r, uint16_t len) {
    if (kind != 0 || len < 0x3C)
        return;
    int s = side_of(d);
    if (!is_our_device(s, d))
        return;
    bt_side_t* b = &bt[s];
    uint32_t now = btstack_run_loop_get_time_ms();

    // Buttons: Joy-Con 2 bytes 4/5/6 have Switch 1's bit order for bytes 3/4/5.
    uint8_t right = r[4], shared_b = r[5], left = r[6];
    uint8_t out_shared = shared_b & 0x3F;
#if C_BUTTON_AS_CAPTURE
    if (shared_b & 0x40)
        out_shared |= 0x20;
#endif
    uint8_t btn0 = s == SIDE_RIGHT ? right : 0;
    uint8_t btn1 = s == SIDE_RIGHT ? (out_shared & (0x02 | 0x04 | 0x10 | 0x20)) : (out_shared & (0x01 | 0x08 | 0x20));
    uint8_t btn2 = s == SIDE_LEFT ? left : 0;

    // Stick, re-centred on the resting point learned at connect.
    const uint8_t* sp = r + (s == SIDE_LEFT ? 0x0A : 0x0D);
    int x = sp[0] | ((sp[1] & 0x0F) << 8);
    int y = (sp[1] >> 4) | (sp[2] << 4);
    if (b->centre_n < STICK_CENTRE_SAMPLES) {
        b->sum_x += x;
        b->sum_y += y;
        if (++b->centre_n == STICK_CENTRE_SAMPLES) {
            int sx = 2048 - b->sum_x / STICK_CENTRE_SAMPLES, sy = 2048 - b->sum_y / STICK_CENTRE_SAMPLES;
            if (abs(sx) < 300 && abs(sy) < 300) {
                b->shift_x = (int16_t)sx;
                b->shift_y = (int16_t)sy;
            }
            printf("# %s stick rest %ld,%ld -> shift %d,%d\n", side_name(s), (long)(b->sum_x / STICK_CENTRE_SAMPLES),
                   (long)(b->sum_y / STICK_CENTRE_SAMPLES), b->shift_x, b->shift_y);
        }
    }
    x += b->shift_x;
    y += b->shift_y;
    x = x < 0 ? 0 : x > 4095 ? 4095 : x;
    y = y < 0 ? 0 : y > 4095 ? 4095 : y;

    // Gyro scale: SDL picks it from the IMU timestamp rate (microseconds -> 34.8 rad/s full scale).
    uint32_t ts = u32le(r + 0x2A);
    if (b->ms0 == 0) {
        b->ms0 = now ? now : 1;
        b->ts0 = ts;
    } else if (!b->scale_known && now - b->ms0 >= 1500 && r[0x30] == 0 && r[0x31] == 0 && r[0x32] == 0 &&
               r[0x33] == 0 && r[0x34] == 0 && r[0x35] == 0 && b->imu_resends < 3) {
        // Motion off (an accelerometer always shows gravity when it is on): the "enable features" setup step
        // was missed (seen on a right Joy-Con 2, 2026-11-25: init step 8 timed out, no IMU). Re-send it.
        // (The IMU clock is no test: the left Joy-Con 2's reads ~3700 ticks/ms and can sit still.)
        static const uint8_t features[4] = {0x27, 0x00, 0x00, 0x00};
        uni_hid_parser_switch2_send_raw_command(d, 0x0c, 0x01, 0x02, features, 4);
        uni_hid_parser_switch2_send_raw_command(d, 0x0c, 0x01, 0x04, features, 4);
        b->imu_resends++;
        printf("# %s motion off: re-sent enable-features (%u/3)\n", side_name(s), b->imu_resends);
        b->ms0 = now;
        b->ts0 = ts;
    } else if (!b->scale_known && now - b->ms0 >= 1500) {
        float rate = (float)(ts - b->ts0) / (float)(now - b->ms0);
        float per_dps = fabsf(rate - 1000.0f) < 100.0f ? 32767.0f / (34.8f * 57.29578f) : 32767.0f / (40.0f * 57.29578f);
        b->gyro_ratio = SWITCH1_GYRO_PER_DPS / per_dps;
        b->scale_known = true;
        printf("# %s IMU clock %.1f ticks/ms -> gyro %.2f raw per deg/s, ratio %.3f\n", side_name(s), rate, per_dps,
               b->gyro_ratio);
    }

    // Motion: Switch 1 axes from Joy-Con 2 axes (derived from SDL's two drivers; PROTOCOL-NOTES point 10).
    int16_t a0 = s16le(r + 0x30), a1 = s16le(r + 0x32), a2 = s16le(r + 0x34);
    int16_t g0 = s16le(r + 0x36), g1 = s16le(r + 0x38), g2 = s16le(r + 0x3A);
    float k = b->gyro_ratio;
    int16_t imu[6];
    if (s == SIDE_LEFT) {
        imu[0] = a1, imu[1] = clamp16(-(float)a0), imu[2] = a2;
        imu[3] = clamp16(g1 * k), imu[4] = clamp16(-g0 * k), imu[5] = clamp16(g2 * k);
    } else {
        imu[0] = a1, imu[1] = a0, imu[2] = clamp16(-(float)a2);
        imu[3] = clamp16(g1 * k), imu[4] = clamp16(g0 * k), imu[5] = clamp16(-g2 * k);
    }

    uint16_t mv = u16le(r + 0x1F);
    b->last_mv = mv;

    shared_lock();
    side_t* p = &g_shared.side[s];
    p->btn[0] = btn0;
    p->btn[1] = btn1;
    p->btn[2] = btn2;
    p->stick[0] = (uint8_t)(x & 0xFF);
    p->stick[1] = (uint8_t)(((x >> 8) & 0x0F) | ((y & 0x0F) << 4));
    p->stick[2] = (uint8_t)(y >> 4);
    memcpy(p->imu, imu, sizeof imu);
    p->battery = battery_level(mv, r[3]);
    p->input_seq++;
    shared_unlock();
}

// ---- Switch 1 Joy-Cons: pass-through (untested with real Joy-Cons) -----------
// Their Bluetooth report 0x30 is the same layout the USB side sends, so it is copied as is.

void uni_hid_parser_switch_raw_report_hook(uni_hid_device_t* d, const uint8_t* r, uint16_t len) {
    if (len < 49 || r[0] != 0x30)
        return;
    int s = side_of(d);
    if (!is_our_device(s, d))
        return;
    shared_lock();
    side_t* p = &g_shared.side[s];
    p->btn[0] = s == SIDE_RIGHT ? r[3] : 0;
    p->btn[1] = r[4];
    p->btn[2] = s == SIDE_LEFT ? r[5] : 0;
    memcpy(p->stick, r + (s == SIDE_LEFT ? 6 : 9), 3);
    p->battery = r[2] >> 4;
    memcpy(p->imu3, r + 13, 36);
    memcpy(p->imu, r + 13, 12);
    p->input_seq++;
    shared_unlock();
}

void uni_hid_parser_switch_raw_spi_hook(uni_hid_device_t* d, uint32_t addr, const uint8_t* data, int len) {
    int s = side_of(d);
    if (s < 0)
        return;
    if ((addr == 0x603D || addr == 0x6046) && len >= 9) {
        memcpy(pending_cal[s].stick, data, 9);
        pending_cal[s].stick_ok = true;
    } else if (addr == 0x6020 && len >= 24) {
        memcpy(pending_cal[s].imu, data, 24);
        pending_cal[s].imu_ok = true;
    }
}

// ---- rumble, lights, console (every 5 ms on the Bluetooth thread) -----------

static uni_hid_device_t* side_device(int s) {
    if (bt[s].slot < 0)
        return NULL;
    return uni_hid_device_get_instance_for_idx(bt[s].slot);
}

static void set_presence(int s, bool present, uni_hid_device_t* d) {
    shared_lock();
    side_t* p = &g_shared.side[s];
    if (present) {
        set_default_side(p);
        p->generation = d ? (uint8_t)generation_of(d) : 2;
        p->raw_stick_cal = p->raw_imu_cal = false;
        if (d && p->generation == 1) {
            p->raw_stick_cal = pending_cal[s].stick_ok;
            p->raw_imu_cal = pending_cal[s].imu_ok;
            memcpy(p->stick_cal_raw, pending_cal[s].stick, 9);
            memcpy(p->imu_cal_raw, pending_cal[s].imu, 24);
        }
        if (d)
            for (int i = 0; i < 6; i++)
                p->mac[i] = d->conn.btaddr[i];
    }
    p->present = present;
    g_shared.presence_seq++;
    shared_unlock();
}

static void play_tone(int s, float hz, float amp, bool high_band) {
    uni_hid_device_t* d = side_device(s);
    if (!d)
        return;
    rumble_bands_t bands = {.hf_hz = 320, .hf_amp = 0, .lf_hz = 160, .lf_amp = 0};
    if (high_band) {
        bands.hf_hz = hz;
        bands.hf_amp = amp;
    } else {
        bands.lf_hz = hz;
        bands.lf_amp = amp;
    }
    uint8_t frame[5];
    bool on = rumble_encode_switch2(&bands, frame);
    uni_hid_parser_switch2_set_raw_rumble(d, on ? frame : NULL);
    printf("# tone %s %s %.0f Hz amp %.2f -> %02x %02x %02x %02x %02x\n", side_name(s), high_band ? "high" : "low", hz,
           amp, frame[0], frame[1], frame[2], frame[3], frame[4]);
}

static int parse_side(const char* t) {
    if (!t)
        return -1;
    if (t[0] == 'l' || t[0] == 'L')
        return SIDE_LEFT;
    if (t[0] == 'r' || t[0] == 'R')
        return SIDE_RIGHT;
    return -1;
}

static void console(char* line) {
    char* argv[8];
    int argc = 0;
    for (char* t = strtok(line, " \t"); t && argc < 8; t = strtok(NULL, " \t"))
        argv[argc++] = t;
    if (!argc)
        return;
    const char* c = argv[0];
    if (!strcmp(c, "help")) {
        printf("# stat | tune <base> <per_octave> <gain> | tone <l|r> <hz> <amp 0-1> <h|l> | tone <l|r> off |\n"
               "# raw <l|r> <hf> <ha> <lf> <la> (hex) | sim <l|r|off> | bye <l|r> | keys [del] | boot\n");
    } else if (!strcmp(c, "stat")) {
        for (int s = 0; s < 2; s++) {
            shared_lock();
            side_t p = g_shared.side[s];
            shared_unlock();
            printf("# %s: present=%d%s slot=%d battery=%u (%u mV) gyro_ratio=%.3f shift=%d,%d inputs=%lu rumble=%lu\n",
                   side_name(s), p.present, bt[s].simulated ? " (simulated)" : "", bt[s].slot, p.battery, bt[s].last_mv,
                   bt[s].gyro_ratio, bt[s].shift_x, bt[s].shift_y, (unsigned long)p.input_seq,
                   (unsigned long)p.rumble_seq);
        }
        printf("# rumble tuning: base %.1f, %.1f per octave, gain %.1f, cap %u\n", g_rumble_tuning.freq_base,
               g_rumble_tuning.freq_per_octave, g_rumble_tuning.amp_gain, g_rumble_tuning.amp_cap);
    } else if (!strcmp(c, "tune") && argc >= 4) {
        g_rumble_tuning.freq_base = strtof(argv[1], NULL);
        g_rumble_tuning.freq_per_octave = strtof(argv[2], NULL);
        g_rumble_tuning.amp_gain = strtof(argv[3], NULL);
        printf("# tuning set\n");
    } else if (!strcmp(c, "tone") && argc >= 3) {
        int s = parse_side(argv[1]);
        if (s < 0)
            return;
        if (!strcmp(argv[2], "off") || argc < 5) {
            uni_hid_device_t* d = side_device(s);
            if (d)
                uni_hid_parser_switch2_set_raw_rumble(d, NULL);
            printf("# tone off\n");
        } else {
            play_tone(s, strtof(argv[2], NULL), strtof(argv[3], NULL), argv[4][0] == 'h');
        }
    } else if (!strcmp(c, "raw") && argc >= 6) {
        int s = parse_side(argv[1]);
        uni_hid_device_t* d = s >= 0 ? side_device(s) : NULL;
        if (!d)
            return;
        uint16_t ha = (uint16_t)strtoul(argv[3], NULL, 16), la = (uint16_t)strtoul(argv[5], NULL, 16);
        if (ha > g_rumble_tuning.amp_cap)
            ha = g_rumble_tuning.amp_cap;
        if (la > g_rumble_tuning.amp_cap)
            la = g_rumble_tuning.amp_cap;
        uint8_t frame[5];
        rumble_pack_switch2((uint16_t)strtoul(argv[2], NULL, 16), ha, (uint16_t)strtoul(argv[4], NULL, 16), la, frame);
        uni_hid_parser_switch2_set_raw_rumble(d, frame);
        printf("# raw rumble set\n");
    } else if (!strcmp(c, "sim") && argc >= 2) {
        // Bench test without Joy-Cons: pretend a side is connected (neutral input).
        if (!strcmp(argv[1], "off")) {
            for (int s = 0; s < 2; s++)
                if (bt[s].simulated) {
                    bt[s].simulated = false;
                    set_presence(s, false, NULL);
                }
        } else {
            int s = parse_side(argv[1]);
            if (s >= 0 && bt[s].slot < 0) {
                bt[s].simulated = true;
                set_presence(s, true, NULL);
                shared_lock();
                for (int i = 0; i < 6; i++)
                    g_shared.side[s].mac[i] = (uint8_t)(0x10 * s + i);
                shared_unlock();
            }
        }
        printf("# sim done\n");
    } else if (!strcmp(c, "mirror") && argc >= 2) {
        g_rumble_mirror = strcmp(argv[1], "off") != 0;
        printf("# rumble mirror %s\n", g_rumble_mirror ? "on (both Joy-Cons play both motors)" : "off (SDL's split)");
    } else if (!strcmp(c, "cmd") && argc >= 5) {
        // cmd <l|r> <cmd> <byte2> <sub> [payload bytes...]  (all hex) - Joy-Con 2 only
        int s = parse_side(argv[1]);
        uni_hid_device_t* d = s >= 0 ? side_device(s) : NULL;
        if (!d || !uni_hid_parser_switch2_is_device(d))
            return;
        uint8_t payload[8];
        uint8_t n = 0;
        for (int i = 5; i < argc && n < sizeof payload; i++)
            payload[n++] = (uint8_t)strtoul(argv[i], NULL, 16);
        uint8_t st = uni_hid_parser_switch2_send_raw_command(d, (uint8_t)strtoul(argv[2], NULL, 16),
                                                             (uint8_t)strtoul(argv[3], NULL, 16),
                                                             (uint8_t)strtoul(argv[4], NULL, 16), payload, n);
        printf("# cmd sent, status %u\n", st);
    } else if (!strcmp(c, "bye") && argc >= 2) {
        int s = parse_side(argv[1]);
        uni_hid_device_t* d = s >= 0 ? side_device(s) : NULL;
        if (d)
            uni_hid_device_disconnect(d);
    } else if (!strcmp(c, "keys")) {
        if (argc >= 2 && !strcmp(argv[1], "del")) {
            uni_bt_del_keys_unsafe();
            printf("# all stored pairings deleted\n");
        } else {
            uni_bt_list_keys_unsafe();
        }
    } else if (!strcmp(c, "boot")) {
        reset_usb_boot(0, 0);
    } else {
        printf("# unknown command '%s' (try help)\n", c);
    }
}

// SDL splits a Joy-Con pair's rumble like an Xbox pad: the strong (low band) motor goes to the left
// Joy-Con, the weak (high band) one to the right. When both are connected, play the stronger of the two
// halves in each band on both, so they vibrate together (console "mirror off" restores the split).

static void merge_bands(rumble_bands_t* mine, const rumble_bands_t* other) {
    if (other->hf_amp > mine->hf_amp) {
        mine->hf_amp = other->hf_amp;
        mine->hf_hz = other->hf_hz;
    }
    if (other->lf_amp > mine->lf_amp) {
        mine->lf_amp = other->lf_amp;
        mine->lf_hz = other->lf_hz;
    }
}

static void timer_cb(btstack_timer_source_t* ts) {
    uint32_t now = btstack_run_loop_get_time_ms();
    side_t snap[2];
    shared_lock();
    snap[0] = g_shared.side[0];
    snap[1] = g_shared.side[1];
    shared_unlock();
    bool both = snap[0].present && snap[1].present && g_rumble_mirror;
    bool any_new = snap[0].rumble_seq != bt[0].rumble_seen || snap[1].rumble_seq != bt[1].rumble_seen;
    for (int s = 0; s < 2; s++) {
        side_t p = snap[s];
        const side_t* o = &snap[1 - s];
        if ((both && any_new) || p.rumble_seq != bt[s].rumble_seen) {
            bt[s].rumble_seen = p.rumble_seq;
            rumble_bands_t bands;
            rumble_decode_switch1(p.rumble, &bands);
            if (both && now - o->rumble_ms <= RUMBLE_TIMEOUT_MS) {
                rumble_bands_t other;
                rumble_decode_switch1(o->rumble, &other);
                merge_bands(&bands, &other);
            }
            if (both)
                p.rumble_ms = o->rumble_ms > p.rumble_ms ? o->rumble_ms : p.rumble_ms;
            uint8_t frame[5];
            bool on = rumble_encode_switch2(&bands, frame);
            uni_hid_device_t* d = side_device(s);
            if (d && p.generation == 1)
                uni_hid_parser_switch_send_raw_rumble(d, p.rumble, p.rumble);  // native: pass through
            else if (d)
                uni_hid_parser_switch2_set_raw_rumble(d, on ? frame : NULL);
            if (on != bt[s].rumbling || bt[s].simulated)
                printf("# rumble %s: %.0f Hz %.2f / %.0f Hz %.2f%s\n", side_name(s), bands.hf_hz, bands.hf_amp,
                       bands.lf_hz, bands.lf_amp, d ? "" : " (no Joy-Con)");
            bt[s].rumbling = on;
        } else if (bt[s].rumbling && now - p.rumble_ms > RUMBLE_TIMEOUT_MS &&
                   (!both || now - o->rumble_ms > RUMBLE_TIMEOUT_MS)) {
            bt[s].rumbling = false;
            uni_hid_device_t* d = side_device(s);
            static const uint8_t neutral[4] = {0x00, 0x01, 0x40, 0x40};
            if (d && p.generation == 1)
                uni_hid_parser_switch_send_raw_rumble(d, neutral, neutral);
            else if (d)
                uni_hid_parser_switch2_set_raw_rumble(d, NULL);
        }
        if (p.leds_seq != bt[s].leds_seen) {
            bt[s].leds_seen = p.leds_seq;
            uni_hid_device_t* d = side_device(s);
            if (d && p.generation == 1)
                uni_hid_parser_switch_set_player_leds(d, p.leds & 0x0F);
            else if (d)
                uni_hid_parser_switch2_set_player_leds(d, p.leds & 0x0F);
            printf("# %s player lights %02x\n", side_name(s), p.leds);
        }
    }

    char line[96];
    bool have = false;
    shared_lock();
    if (g_shared.cmd_pending) {
        memcpy(line, g_shared.cmd, sizeof line);
        line[sizeof line - 1] = 0;
        g_shared.cmd_pending = false;
        have = true;
    }
    shared_unlock();
    if (have)
        console(line);

    btstack_run_loop_set_timer(ts, 5);
    btstack_run_loop_add_timer(ts);
}

// ---- platform callbacks ---------------------------------------------------

static void plat_init(int argc, const char** argv) {
    ARG_UNUSED(argc);
    ARG_UNUSED(argv);
    for (int s = 0; s < 2; s++) {
        bt[s].slot = -1;
        bt[s].gyro_ratio = 1.0f;
    }
    printf("# joycon adapter: init\n");
}

static void plat_on_init_complete(void) {
    printf("# joycon adapter: scanning. Hold a Joy-Con's sync button to pair it.\n");
    uni_bt_start_scanning_and_autoconnect_unsafe();
    uni_bt_list_keys_unsafe();
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
    btstack_run_loop_set_timer_handler(&g_timer, timer_cb);
    btstack_run_loop_set_timer(&g_timer, 5);
    btstack_run_loop_add_timer(&g_timer);
}

static uni_error_t plat_on_device_discovered(bd_addr_t addr, const char* name, uint16_t cod, uint8_t rssi) {
    ARG_UNUSED(addr);
    ARG_UNUSED(cod);
    ARG_UNUSED(rssi);
    printf("# discovered '%s'\n", name ? name : "");
    return UNI_ERROR_SUCCESS;
}

static void plat_on_device_connected(uni_hid_device_t* d) {
    printf("# connected slot %d\n", uni_hid_device_get_idx_for_instance(d));
}

static void plat_on_device_disconnected(uni_hid_device_t* d) {
    int slot = uni_hid_device_get_idx_for_instance(d);
    for (int s = 0; s < 2; s++) {
        if (bt[s].slot == slot && !bt[s].simulated) {
            printf("# %s Joy-Con disconnected\n", side_name(s));
            bt[s].slot = -1;
            memset(&pending_cal[s], 0, sizeof pending_cal[s]);
            set_presence(s, false, NULL);
        }
    }
}

static uni_error_t plat_on_device_ready(uni_hid_device_t* d) {
    int s = side_of(d);
    if (s < 0) {
        printf("# not a Joy-Con (pid %04x): ignored\n", d->product_id);
        return UNI_ERROR_IGNORE_DEVICE;
    }
    if (bt[s].slot >= 0 || bt[s].simulated) {
        printf("# a %s Joy-Con is already connected: ignoring this one\n", side_name(s));
        return UNI_ERROR_IGNORE_DEVICE;
    }
    int slot = uni_hid_device_get_idx_for_instance(d);
    bt_side_t* b = &bt[s];
    memset(b, 0, sizeof *b);
    b->slot = slot;
    b->gyro_ratio = 1.0f;  // Bluepad32's assumption (14.3 raw per deg/s) until the IMU clock is measured
    int gen = generation_of(d);
    printf("# %s Joy-Con%s ready in slot %d%s\n", side_name(s), gen == 2 ? " 2" : " (Switch 1)", slot,
           gen == 1 ? (pending_cal[s].stick_ok ? ", own calibration" : ", default calibration") : "");
    set_presence(s, true, d);
    if (gen == 2)
        uni_hid_parser_switch2_set_player_leds(d, 0x01);
    else
        uni_hid_parser_switch_set_player_leds(d, 0x01);
    return UNI_ERROR_SUCCESS;
}

static void plat_on_controller_data(uni_hid_device_t* d, uni_controller_t* ctl) {
    ARG_UNUSED(d);
    ARG_UNUSED(ctl);  // Joy-Con 2 reports are handled raw in the hook above
}

static const uni_property_t* plat_get_property(uni_property_idx_t idx) {
    ARG_UNUSED(idx);
    return NULL;
}

static void plat_on_oob_event(uni_platform_oob_event_t event, void* data) {
    ARG_UNUSED(event);
    ARG_UNUSED(data);
}

struct uni_platform* bt_side_platform(void) {
    static struct uni_platform plat = {
        .name = "Joy-Con adapter",
        .init = plat_init,
        .on_init_complete = plat_on_init_complete,
        .on_device_discovered = plat_on_device_discovered,
        .on_device_connected = plat_on_device_connected,
        .on_device_disconnected = plat_on_device_disconnected,
        .on_device_ready = plat_on_device_ready,
        .on_oob_event = plat_on_oob_event,
        .on_controller_data = plat_on_controller_data,
        .get_property = plat_get_property,
    };
    return &plat;
}
