// State shared between core 0 (Bluetooth, Bluepad32) and core 1 (USB, TinyUSB).
// Every access goes through shared_lock()/shared_unlock() (a hardware spin lock).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SIDE_RIGHT 0  // USB HID interface 0, as on Nintendo's charging grip
#define SIDE_LEFT 1   // USB HID interface 1

typedef struct {
    // Written by core 0 ---------------------------------------------------
    bool present;          // a Joy-Con for this side is connected and set up
    uint8_t generation;    // 1 = Switch 1 Joy-Con, 2 = Joy-Con 2
    uint8_t btn[3];        // Switch 1 report bytes 3, 4, 5 (right, shared, left)
    uint8_t stick[3];      // packed 12-bit stick in Switch 1 layout
    int16_t imu[6];        // latest motion sample in Switch 1 axes/units: accel x,y,z, gyro x,y,z
    uint8_t battery;       // Switch 1 battery nibble: 8 full, 6, 4, 2, 0 empty (bit 0 = charging)
    uint16_t stick_cal[6]; // Switch 1 factory calibration values (see usb_side.c)
    uint8_t mac[6];        // the real controller's Bluetooth address
    uint32_t input_seq;    // bumps on every new input report
    // Switch 1 Joy-Cons only: their own data, passed through untouched
    bool raw_stick_cal;          // stick_cal_raw holds the Joy-Con's factory stick calibration
    bool raw_imu_cal;            // imu_cal_raw holds its factory motion calibration
    uint8_t stick_cal_raw[9];    // SPI 0x603D (left) or 0x6046 (right)
    uint8_t imu_cal_raw[24];     // SPI 0x6020
    int16_t imu3[18];            // the report's three motion samples

    // Written by core 1 ---------------------------------------------------
    uint8_t rumble[4];     // last Switch 1 HD rumble frame Steam sent for this side
    uint32_t rumble_seq;   // bumps on every rumble packet
    uint32_t rumble_ms;    // when it arrived
    uint8_t leds;          // player lights requested by the PC (subcommand 0x30)
    uint32_t leds_seq;
} side_t;

typedef struct {
    side_t side[2];
    uint32_t presence_seq;  // core 0 bumps it when a side appears or disappears: core 1 re-plugs USB
    char cmd[96];           // a console command for core 0 (from the USB serial port)
    bool cmd_pending;
} shared_t;

extern shared_t g_shared;
void shared_init(void);
void shared_lock(void);
void shared_unlock(void);
