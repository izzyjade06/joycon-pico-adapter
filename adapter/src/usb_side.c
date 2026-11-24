// Core 1: presents the connected Joy-Cons to the PC as Nintendo's Joy-Con Charging Grip
// (057E:200E; interface 0 = right Joy-Con, interface 1 = left), using the Switch 1 USB protocol
// that SDL and Steam speak (SDL_hidapi_switch.c; dekuNukem's reverse-engineering notes).
// Tested against Steam with fake inputs on 2026-11-24 (C:\Modding\joycon-usb-test).
#include "usb_side.h"

#include <string.h>

#include "log.h"
#include "pico/bootrom.h"
#include "pico/flash.h"
#include "pico/stdlib.h"
#include "shared.h"
#include "tusb.h"

typedef struct {
    bool streaming;  // started by USB command 0x80 0x04
    bool reply_pending;
    uint8_t reply_id;  // 0x21 or 0x81
    uint8_t reply[63];
    uint8_t timer;
    uint32_t last_stream_ms;
} joycon_t;

static joycon_t jc[2];
static side_t snap[2];  // copy of the shared state, refreshed every loop

#define DEV_TYPE(side) ((side) == SIDE_LEFT ? 0x01 : 0x02)

// IMU factory calibration (0x6020..0x6037): zero offsets, accel 0x4000 per 4 g, gyro 0x343B per 936 deg/s.
// Core 0 converts the Joy-Con 2's motion into exactly these units.
static const uint8_t spi_imu_factory[24] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x40, 0x00, 0x40,
                                            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3B, 0x34, 0x3B, 0x34, 0x3B, 0x34};
// Body/button colours 0x6050..0x605B: light purple (left) and light green (right), the user's pair.
static const uint8_t spi_colours_left[12] = {0xB4, 0xA0, 0xE6, 0x1E, 0x1E, 0x1E, 0xB4, 0xA0, 0xE6, 0xB4, 0xA0, 0xE6};
static const uint8_t spi_colours_right[12] = {0xA6, 0xE6, 0xA0, 0x1E, 0x1E, 0x1E, 0xA6, 0xE6, 0xA0, 0xA6, 0xE6, 0xA0};

static void pack12(uint8_t* o, uint16_t x, uint16_t y) {
    o[0] = (uint8_t)(x & 0xFF);
    o[1] = (uint8_t)(((x >> 8) & 0x0F) | ((y & 0x0F) << 4));
    o[2] = (uint8_t)(y >> 4);
}

// Factory stick calibration: left at 0x603D (above-centre span, centre, below-centre span),
// right at 0x6046 (centre, below, above). stick_cal = centre x,y, above x,y, below x,y.
static uint8_t stick_cal_byte(int side, uint32_t off) {
    const uint16_t* c = snap[side].stick_cal;
    uint8_t b[9];
    if (side == SIDE_LEFT) {
        pack12(b, c[2], c[3]);
        pack12(b + 3, c[0], c[1]);
        pack12(b + 6, c[4], c[5]);
    } else {
        pack12(b, c[0], c[1]);
        pack12(b + 3, c[4], c[5]);
        pack12(b + 6, c[2], c[3]);
    }
    return b[off];
}

static uint8_t spi_read_byte(int side, uint32_t addr) {
    // Switch 1 Joy-Cons: serve their own factory calibration where we have it.
    if (addr >= 0x603D && addr <= 0x6045)
        return snap[SIDE_LEFT].raw_stick_cal ? snap[SIDE_LEFT].stick_cal_raw[addr - 0x603D]
                                             : stick_cal_byte(SIDE_LEFT, addr - 0x603D);
    if (addr >= 0x6046 && addr <= 0x604E)
        return snap[SIDE_RIGHT].raw_stick_cal ? snap[SIDE_RIGHT].stick_cal_raw[addr - 0x6046]
                                              : stick_cal_byte(SIDE_RIGHT, addr - 0x6046);
    if (addr >= 0x6020 && addr <= 0x6037)
        return snap[side].raw_imu_cal ? snap[side].imu_cal_raw[addr - 0x6020] : spi_imu_factory[addr - 0x6020];
    if (addr >= 0x6050 && addr <= 0x605B)
        return (side == SIDE_LEFT ? spi_colours_left : spi_colours_right)[addr - 0x6050];
    if (addr == 0x601B)
        return 0x01;  // colours present
    if (addr == 0x6012)
        return DEV_TYPE(side);
    return 0xFF;  // erased flash: no user calibration
}

static void fill_state(int side, uint8_t* s /* 12 bytes */) {
    joycon_t* j = &jc[side];
    const side_t* p = &snap[side];
    s[0] = j->timer++;
    s[1] = (uint8_t)((p->battery & 0x0F) << 4) | 0x07;  // battery, connection: Joy-Con (3 << 1) | USB powered
    s[2] = p->btn[0];
    s[3] = p->btn[1];
    s[4] = p->btn[2];
    memset(s + 5, 0, 6);
    memcpy(side == SIDE_LEFT ? s + 5 : s + 8, p->stick, 3);
    s[11] = 0x80;  // vibrator byte
}

static void queue_reply(int side, uint8_t id, const uint8_t* data, size_t len) {
    joycon_t* j = &jc[side];
    memset(j->reply, 0, sizeof j->reply);
    if (len > sizeof j->reply)
        len = sizeof j->reply;
    memcpy(j->reply, data, len);
    j->reply_id = id;
    j->reply_pending = true;
}

static void reply_subcommand(int side, uint8_t ack, uint8_t subcmd, const uint8_t* data, size_t len) {
    uint8_t r[63] = {0};
    fill_state(side, r);
    r[12] = ack;
    r[13] = subcmd;
    if (len > sizeof r - 14)
        len = sizeof r - 14;
    if (data)
        memcpy(r + 14, data, len);
    queue_reply(side, 0x21, r, sizeof r);
}

static bool rumble_silent(const uint8_t* m) {
    // Amplitude codes zero in both bands (frequency bits don't matter).
    return (m[1] & 0xFE) == 0 && (m[3] <= 0x40) && !(m[2] & 0x80);
}

static void take_rumble(int side, const uint8_t* buf, uint16_t len) {
    if (len < 10)
        return;
    const uint8_t* own = side == SIDE_LEFT ? buf + 2 : buf + 6;
    const uint8_t* other = side == SIDE_LEFT ? buf + 6 : buf + 2;
    const uint8_t* use = (rumble_silent(own) && !rumble_silent(other)) ? other : own;
    shared_lock();
    memcpy(g_shared.side[side].rumble, use, 4);
    g_shared.side[side].rumble_seq++;
    g_shared.side[side].rumble_ms = to_ms_since_boot(get_absolute_time());
    shared_unlock();
}

static void handle_output(int side, const uint8_t* buf, uint16_t len) {
    if (len < 2 || !snap[side].present)
        return;  // empty slot: stay silent, so SDL drops this interface
    uint8_t id = buf[0];
    if (id == 0x80) {
        uint8_t cmd = buf[1];
        uint8_t r[63] = {0};
        r[0] = cmd;
        switch (cmd) {
            case 0x01:  // status: device type + MAC (little-endian here)
                r[2] = DEV_TYPE(side);
                for (int i = 0; i < 6; i++)
                    r[3 + i] = snap[side].mac[5 - i];
                queue_reply(side, 0x81, r, sizeof r);
                break;
            case 0x02:
            case 0x03:  // handshake, high speed
                queue_reply(side, 0x81, r, sizeof r);
                break;
            case 0xB0:  // development: reboot into BOOTSEL for reflashing
                reset_usb_boot(0, 0);
                break;
            case 0x04:  // force USB: start reports, no ack
                jc[side].streaming = true;
                break;
            case 0x05:
                jc[side].streaming = false;
                break;
            default:
                queue_reply(side, 0x81, r, sizeof r);
                break;
        }
        return;
    }
    if (id == 0x10) {  // rumble only
        take_rumble(side, buf, len);
        return;
    }
    if (id == 0x01 && len >= 11) {  // rumble + subcommand
        take_rumble(side, buf, len);
        uint8_t sub = buf[10];
        const uint8_t* arg = buf + 11;
        switch (sub) {
            case 0x02: {  // device info
                uint8_t d[12] = {0x04, 0x33, DEV_TYPE(side), 0x02};
                memcpy(d + 4, snap[side].mac, 6);
                d[10] = 0x01;
                d[11] = 0x01;
                reply_subcommand(side, 0x82, sub, d, sizeof d);
                break;
            }
            case 0x10: {  // SPI flash read
                uint32_t addr = arg[0] | (arg[1] << 8) | (arg[2] << 16) | ((uint32_t)arg[3] << 24);
                uint8_t n = arg[4];
                if (n > 29)
                    n = 29;
                uint8_t d[34];
                memcpy(d, arg, 5);
                for (uint8_t i = 0; i < n; i++)
                    d[5 + i] = spi_read_byte(side, addr + i);
                reply_subcommand(side, 0x90, sub, d, 5 + n);
                break;
            }
            case 0x30:  // player lights
                shared_lock();
                g_shared.side[side].leds = arg[0];
                g_shared.side[side].leds_seq++;
                shared_unlock();
                reply_subcommand(side, 0x80, sub, NULL, 0);
                break;
            default:  // 0x03 report mode, 0x40 IMU on, 0x48 vibration on, 0x38 home light, ...: plain ack
                reply_subcommand(side, 0x80, sub, NULL, 0);
                break;
        }
    }
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, uint8_t const* buffer,
                           uint16_t bufsize) {
    (void)type;
    if (instance > 1)
        return;
    if (report_id != 0) {  // ID split off by TinyUSB: rebuild "id + data"
        uint8_t tmp[64];
        tmp[0] = report_id;
        if (bufsize > 63)
            bufsize = 63;
        memcpy(tmp + 1, buffer, bufsize);
        handle_output(instance, tmp, bufsize + 1);
    } else {
        handle_output(instance, buffer, bufsize);
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, uint8_t* buffer,
                               uint16_t reqlen) {
    (void)instance;
    (void)report_id;
    (void)type;
    (void)buffer;
    (void)reqlen;
    return 0;
}

static void service(int side) {
    joycon_t* j = &jc[side];
    if (!tud_hid_n_ready(side))
        return;
    if (j->reply_pending) {
        j->reply_pending = false;
        tud_hid_n_report(side, j->reply_id, j->reply, sizeof j->reply);
        return;
    }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (j->streaming && snap[side].present && now - j->last_stream_ms >= 15) {
        j->last_stream_ms = now;
        uint8_t r[63] = {0};
        fill_state(side, r);
        if (snap[side].generation == 1) {
            memcpy(r + 12, snap[side].imu3, 36);  // the Switch 1 Joy-Con's own three samples
        } else {
            // Three motion samples (5 ms apart on a real Joy-Con); repeat the latest Joy-Con 2 sample.
            for (int k = 0; k < 3; k++)
                memcpy(r + 12 + k * 12, snap[side].imu, 12);
        }
        tud_hid_n_report(side, 0x30, r, sizeof r);
    }
}

static void replug(void) {
    tud_disconnect();
    uint32_t until = to_ms_since_boot(get_absolute_time()) + 300;
    while (to_ms_since_boot(get_absolute_time()) < until)
        tud_task();
    memset(jc, 0, sizeof jc);
    tud_connect();
}

void usb_core1_main(void) {
    flash_safe_execute_core_init();  // let core 0 write pairings to flash safely
    tusb_rhport_init_t dev_init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO};
    tusb_init(0, &dev_init);
    uint32_t seen_presence = 0;
    while (true) {
        shared_lock();
        snap[0] = g_shared.side[0];
        snap[1] = g_shared.side[1];
        uint32_t presence = g_shared.presence_seq;
        shared_unlock();
        if (presence != seen_presence) {
            seen_presence = presence;
            replug();  // Steam/SDL only look at a grip's slots when it is plugged in
        }
        tud_task();
        service(SIDE_RIGHT);
        service(SIDE_LEFT);
        log_usb_task();
    }
}
