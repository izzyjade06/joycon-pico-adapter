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
3. **IMU timestamp / temperature.** SDL (USB 0x2B) = BLE **uint32 at 0x2A-0x2D**: the IMU timestamp. So Bluepad32's "uint16 timestamp at 42-43, int8 temperature at 43" is wrong; temperature is int16 at 0x2E (joycon2android, 25 + raw/127 C). The timestamp rate picks the gyro scale (point 2). Check in captures.
4. **Axis directions.** SDL remaps accel X, Y, Z = raw X, raw Z, -raw Y and gyro the same way (to SDL's convention). Switch 1 Joy-Con axes differ again per side. Check by tilting each Joy-Con: flat, nose up, rolled right.
5. **Stick calibration.** Bluepad32 reads the *user* calibration at SPI 0x1FC042 only and falls back to centre 2048, span 1600. joycon2android: factory calibration at 0x0130A8 (left) / 0x0130E8 (right), 9 bytes each, in Switch 1's own format (centre, span above, span below), but only verified on the GameCube controller; Joy-Con 2 rest measured ~2014-2157, travel ~±1250. Plan: read both, compare with live extremes, then hand Steam a Switch 1-format factory calibration (SPI 0x603D, which our fake already serves).
6. **Rumble frequency units.** Nobody publishes the mapping from the 10-bit frequency field to Hz. Hypothesis from SDL defaults: 0x187/0x112 = 320/160 Hz gives ~117 steps per octave. Test by feel, with the grip charging (from 2026-11-27).
7. **Report rate.** joycon2android: a report every 30 ms by default, 15 ms with a faster connection priority. Switch 1 sends every 15 ms. We want 15 ms: Bluepad32 sets connection parameters in SW2_STATE_READY; check the interval it gets.
8. **Init / feature mask.** Bluepad32 enables features 0x27 (buttons, sticks, IMU, rumble). joycon2android: init 0C 91 01 02 ... and 0C 91 01 04 ..., mask 0xFF includes the mouse. Mouse isn't needed for Steam; leave at 0x27 unless the IMU is missing.

9. **SPI read byte 2.** Bluepad32 frames every command with byte 2 = 0x01, including its SPI calibration read; joycon2android says an SPI read with 0x01 gets **no reply** and needs 0x00 (HandHeldLegend's procon2tool sends 0x00). Bluepad32 comments claim its read is hardware-verified. Check: watch for the calibration reply at connect; then `spi 0 1 1fc042 b` vs `spi 0 0 1fc042 b`.
10. **Motion axes to Switch 1.** From SDL's two drivers (both end in the same PlayStation-style frame; Switch 2 USB: accel = (r0, r2, -r1), Switch 1: (-v1, v2, -v0), right Joy-Con also negates x and y): Switch 1 raw from Joy-Con 2 raw r = **left (r1, -r0, r2)**, **right (r1, r0, -r2)**, same for gyro. Assumes the BLE report uses the same axes as USB. Check with --tilt: flat, nose up, rolled.
11. **Flow-control warnings** (HCI 0x0c35 status 0x12): leave ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL on; pico-sdk sets it deliberately ("to avoid cyw43 shared bus overrun") and the 2026-11-24 two-controller test ran fine with the warnings.

## Joy-Con 2 extras with no Switch 1 slot
C button (byte 5, 0x40), the mouse sensor, magnetometer, battery current, temperature. Plan: C → Capture on the right Joy-Con's report (option), the rest dropped.

## Bench test 2026-11-24 (adapter firmware, simulated Joy-Cons, Steam with combining off)
- Enumerates as 057E:200E: two HID game controllers + "USB Serial Device" (COM5); Bluetooth and USB run together on the two cores.
- `sim l`: Steam Type 39 (left Joy-Con), stable. `sim r` after it: re-plug, Steam Type 40 + 39, stable for 30 s+ (no hid_read failures).
- `sim off`: Steam removes both; it re-probes the grip and adds nothing (empty slots stay silent) - as designed.
- Steam's player-light subcommand reaches core 0 (right 01, left 03).
- SDL3 rumble 0xC000/0x4000: decoded 150 Hz 0.76 (low band) / 150 Hz 0.25 (high band) = SDL's own constants (0x74 / 0x3d = 150 Hz).

## First real Joy-Con 2 session (2026-11-25)
- Both arrived ~3.27 V (about 70-75%). Left + right connected at once; Steam Type 39 + 40; all buttons, both sticks (full range), left gyro (11k+ samples).
- Sideways mapping in SDL: d-pad/face -> Y/B/X/A, SL/SR -> shoulders, L/ZL or R/ZR -> paddles, Minus/Plus -> Start, Capture (left) and Home -> Steam button. C not seen.
- Right Joy-Con once missed init step 8 (0c/04 enable features) -> no IMU; adapter now re-sends enable-features when the IMU clock (u32 @0x2A) doesn't move. IMU clock: left ~3700 ticks/ms, right ~106 ticks/ms; both -> 14.3 raw per deg/s path.
- Point 9 settled: SPI read with byte2 0x01 DOES reply (user cal at 0x1FC042 all FF on this unit).
- Init step 12 (01/01) replies with byte1 0x04, which Bluepad32 filters -> "timeout" (harmless).
- Pairing: Bluepad32 sent the host address MSB-first; fixed to little-endian + second address (lowest byte - 1), plus 03/07 (second address + reversed LTK, LTK = A1 xor B1 from the 15/04 reply) and 03/09. Joy-Con acks both.
- OPEN: idle drops (reason 0x08) after 15 s .. 4 min, with or without the full pairing, on capture firmware too (not the adapter's USB side). After a drop a button press produces NO advertisement (logged all adverts from 30:89:EC). Next theory: link-layer encryption with the LTK (store in le_device_db, start encryption after pairing) - untested anywhere (joycon2android notes it as untested).

## SOLVED 2026-11-25: idle drops and button-press reconnect
- Cause: the link was never encrypted. With LE Start Encryption (rand 0, ediv 0, LTK = A1 xor B1 in the byte order derived, i.e. ltk[i] = A1[i] ^ B1[i] with A1 = sw2_ltk1[1..16], B1 = 15/04 reply bytes 9..24) the Joy-Con 2 accepts ("Connection encrypted: 1") and stayed up 8+ min idle (before: drops after 15 s - 4 min).
- Button-press wake works once the full pairing (LE address + 03/07 + 03/09) is stored: "wake advertisement for us" -> reconnect without SYNC.
- Keys are saved in BTstack TLV (tags 'JC2'0..7: address + LTK) and used on reconnect; the start-encryption command is retried from the 5 ms keep-alive tick (first attempt at READY returns 0x0C, busy).
- Joy-Cons paired before this fix (the left one) need ONE SYNC press to re-pair.

## Confirmed in play (2026-11-26)
- Nintendo Land in Cemu: motion controls correct (point 10 axis mapping verified), rumble good with both-motor mirroring.
