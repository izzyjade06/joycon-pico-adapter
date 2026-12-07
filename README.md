# Joy-Con Pico adapter

Firmware for a Raspberry Pi Pico 2 W that connects Nintendo Switch 2 Joy-Cons (Joy-Con 2) and original
Switch Joy-Cons over Bluetooth and presents them to a PC over USB as a Joy-Con charging grip. Steam, SDL
and emulators then see them as ordinary wired Joy-Cons, with no Bluetooth pairing on the PC side.

It exists because Joy-Con 2 support on PCs is still patchy, and a wired grip that every program already
understands avoids that.

## Status

Working, tested by one person on one pair of Joy-Con 2 (November 2026). Original Switch Joy-Cons are
handled by the code but haven't been tested with real ones yet.

- Left and right Joy-Con 2 connected at the same time, stable for long idle periods.
- All buttons and both sticks, full range.
- Motion (gyro and accelerometer): correct in play, tested with Nintendo Land in Cemu.
- Rumble: Steam's and SDL's rumble is translated to the Joy-Cons. By default both motors play on both
  Joy-Cons when they're used as a pair; the console command `mirror off` restores the left/right split.
- Reconnecting: after the first pairing, pressing a button on a Joy-Con wakes it and it reconnects by
  itself. Joy-Cons paired with an older build need one press of the sync button to pair again.
- Not supported yet: the Joy-Con 2 mouse sensor, the C button, NFC, and the player lights beyond what
  Steam sends.

Steam combines a left and right Joy-Con from a USB grip in its own way. If Steam drops them, start it
with the environment variable `SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS=0`; then Steam sees two separate
Joy-Cons.

## How it works

- Core 0 runs [Bluepad32](https://github.com/ricardoquesada/bluepad32) (Bluetooth, on BTstack). It needs
  the `joycon-adapter` branch of [izzyjade06/bluepad32](https://github.com/izzyjade06/bluepad32/tree/joycon-adapter),
  which adds raw report, rumble and SPI hooks and fixes Switch 2 pairing and link encryption.
- Core 1 runs TinyUSB and presents a charging grip (USB ID 057E:200E, the grip's own Nintendo ID, so
  Steam and SDL recognise it) with two controllers, plus a serial port named "Joy-Con adapter log".
- Joy-Con 2 reports are translated to the original Joy-Con report format, including motion and rumble.
- Pairing keys are kept in the Pico's flash, so Joy-Cons reconnect after a power cycle.

`PROTOCOL-NOTES.md` has the protocol details, what each test showed and what was fixed.

## Folders

- `adapter/`: the adapter firmware. `adapter/joycon_adapter.uf2` is a ready-built copy.
- `capture/`: separate firmware that only logs a Joy-Con 2's traffic, for protocol research.
  `capture/capture_host.ps1` records its output and `capture/decode.py` decodes it.
- `tools/`: scripts that apply the Bluepad32 changes, and build versions of them for sending upstream.

## Install

1. Hold BOOTSEL on the Pico 2 W while plugging it in. It appears as a USB drive.
2. Copy `adapter/joycon_adapter.uf2` onto it. The Pico restarts as the adapter.
3. Press the sync button on each Joy-Con. They pair and appear in Steam.

## Build

Needs the Pico SDK (with its BTstack), CMake and the ARM toolchain, plus a checkout of the Bluepad32
branch above. Set `BLUEPAD32_ROOT` to that checkout:

```
cmake -S adapter -B adapter/build -DBLUEPAD32_ROOT=/path/to/bluepad32 -DPICO_BOARD=pico2_w
cmake --build adapter/build
```

## Log and console

The "Joy-Con adapter log" serial port prints connections and errors, and takes commands
(`stat`, `mirror off`, `boot` to restart into the USB drive, and test commands such as `sim l`).
`adapter/adapter_log.ps1` logs it on Windows and passes on commands written to a `commands.txt` file.

## Credits and license

- Bluepad32 by Ricardo Quesada; BTstack by BlueKitchen; TinyUSB; the Pico SDK by Raspberry Pi.
  Protocol research also drew on SDL, joycon2android and joycon2-connector.
- This project was written primarily by Claude Code (Anthropic's AI coding tool), directed and tested
  by izzyjade06.
- This project's own code is under the Apache License 2.0 (see `LICENSE`), the same as Bluepad32.
- The ready-built `.uf2` files include BTstack, whose license allows free use and sharing for
  non-commercial purposes only. See `NOTICE`.

Not affiliated with or endorsed by Nintendo.
