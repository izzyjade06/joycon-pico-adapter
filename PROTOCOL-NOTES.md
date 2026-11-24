# Joy-Con 2 protocol cross-check (2026-11-24)

Sources compared:
- Bluepad32 5.0.0-beta1, `src/components/bluepad32/parser/uni_hid_parser_switch2.c` (BLE, what our firmware runs).
- SDL `src/joystick/hidapi/SDL_hidapi_switch2.c` (USB; USB reports have one extra leading byte, so USB offset = BLE offset + 1).
- JoeGeC/joycon2android `docs/protocol.md` (BLE, measured on real Joy-Con 2, Android).
- Misaka10571/joycon2-connector `src/JoyConDecoder.cpp` and README table (BLE, Windows).

## Agreed by all sources (safe to build on)
| Field | BLE offset | Notes |
|---|---|---|
| Buttons | bytes 4, 5, 6 | byte 4 right: Y X B A SR SL R ZR (bits 0-7); byte 5: Minus Plus RS LS Home Capture C; byte 6 left: Down Up Right Left SR SL L ZL. Same bit order as Switch 1 Joy-Con report bytes 3/4/5 (right/shared/left), so copy byte by byte. |
| Back paddles | byte 7 | 0x01 GR, 0x02 GL (Pro Controller 2 only; Joy-Con 2 have none). |
| Left stick | 0x0A..0x0C | 12-bit X/Y packed, identical packing to Switch 1. A right Joy-Con's left-stick bytes are garbage, and vice versa. |
| Right stick | 0x0D..0x0F | same |
| Accelerometer | 0x30..0x35 | int16 X,Y,Z, 4096 LSB/g (±8 g). Same scale as Switch 1 (±8 g mode, 4096/g). |
| Gyroscope | 0x36..0x3B | int16 X,Y,Z |
| Rumble packet | write without response | `00`, then `0x50 | counter(0-15)`, then three 5-byte subframes; subframe = 40-bit LE: bits 0-9 high freq, 10-19 high amp, 20-29 low freq, 30-39 low amp; amp max 0x3FF. SDL defaults: high 0x187, low 0x112, amp capped at 29000/65535 (~0x1C4). |
| Rumble cadence | ~12 ms per packet (SDL); Bluepad32 sends every 5 ms as keep-alive |

## Conflicts and unknowns, to settle with captures on 2026-11-25
1. **Battery.** Bluepad32 reads byte 3 as a percentage 0-100. joycon2android and joycon2-connector say byte 3 is the low byte of the button word (always 0) and battery is a **voltage** (uint16 at 0x1F, volts = raw/1000, reads ~0.6 V low; joycon2android maps 3.3/3.6/3.76/3.9/4.2 V minus 0.6 V to Nintendo's levels). Expect the voltage version to be right. Check: log byte 3 and bytes 0x1F-0x20.
2. **Gyro scale.** SDL picks per controller from the IMU timestamp rate: 34.8 rad/s full scale (16.4 LSB per deg/s) when timestamps are microseconds, else 40 rad/s (14.3 LSB per deg/s). Bluepad32 hard-codes 13371 per 936 deg/s = 14.3 LSB per deg/s (SDL's second case). The docs' "48000 = 360 deg/s" (133 LSB per deg/s) disagrees with both; it appears in both community docs, likely copied from one source. Switch 1 is ~14.25 LSB per deg/s (±2000 dps), so with SDL's second case it's nearly a copy. Check: timestamp rate over 100 samples, plus a 360-degree turn on a table, integrated.
3. **IMU timestamp / temperature.** Bluepad32: timestamp uint16 at 42-43, temperature int8 at 43 (overlapping, so one is wrong). joycon2android: temperature int16 at 0x2E. SDL reads a sensor timestamp too. Check in captures.
4. **Axis directions.** SDL remaps accel X, Y, Z = raw X, raw Z, -raw Y and gyro the same way (to SDL's convention). Switch 1 Joy-Con axes differ again per side. Check by tilting each Joy-Con: flat, nose up, rolled right.
5. **Stick calibration.** Bluepad32 reads the *user* calibration at SPI 0x1FC042 only and falls back to centre 2048, span 1600. joycon2android: factory calibration at 0x0130A8 (left) / 0x0130E8 (right), 9 bytes each, in Switch 1's own format (centre, span above, span below), but only verified on the GameCube controller; Joy-Con 2 rest measured ~2014-2157, travel ~±1250. Plan: read both, compare with live extremes, then hand Steam a Switch 1-format factory calibration (SPI 0x603D, which our fake already serves).
6. **Rumble frequency units.** Nobody publishes the mapping from the 10-bit frequency field to Hz. Hypothesis from SDL defaults: 0x187/0x112 = 320/160 Hz gives ~117 steps per octave. Test by feel, with the grip charging (from 2026-11-27).
7. **Report rate.** joycon2android: a report every 30 ms by default, 15 ms with a faster connection priority. Switch 1 sends every 15 ms. We want 15 ms: Bluepad32 sets connection parameters in SW2_STATE_READY; check the interval it gets.
8. **Init / feature mask.** Bluepad32 enables features 0x27 (buttons, sticks, IMU, rumble). joycon2android: init 0C 91 01 02 ... and 0C 91 01 04 ..., mask 0xFF includes the mouse. Mouse isn't needed for Steam; leave at 0x27 unless the IMU is missing.

## Joy-Con 2 extras with no Switch 1 slot
C button (byte 5, 0x40), the mouse sensor, magnetometer, battery current, temperature. Plan: C → Capture on the right Joy-Con's report (option), the rest dropped.
