"""Decode a Joy-Con 2 capture log from the capture firmware.

python -I decode.py <log> [--slot N] [--buttons] [--spin T0 T1] [--fields] [--replies] [--tilt]
  (default)   summary per controller: report rate, counter clock, battery candidates,
              temperature candidates, sticks, motion at rest
  --fields    per-byte variation map (which offsets change, and their ranges)
  --buttons   every button press/release with its time
  --replies   every command reply in hex
  --spin T0 T1   integrate the gyro between Pico times T0 and T1 (ms) for a known turn
  --tilt      accelerometer average per 1 s window (for axis-direction checks)
Times are the Pico's millisecond clock printed in each line.
"""
import statistics as st
import struct
import sys

BUTTONS = {  # bit index in the 32-bit word read from bytes 4..7 (byte 4 = bits 0-7)
    0: "Y", 1: "X", 2: "B", 3: "A", 4: "SR(R)", 5: "SL(R)", 6: "R", 7: "ZR",
    8: "Minus", 9: "Plus", 10: "RS", 11: "LS", 12: "Home", 13: "Capture", 14: "C", 15: "bit15",
    16: "Down", 17: "Up", 18: "Right", 19: "Left", 20: "SR(L)", 21: "SL(L)", 22: "L", 23: "ZL",
    24: "GR", 25: "GL", 26: "bit26", 27: "bit27", 28: "bit28", 29: "bit29", 30: "bit30", 31: "bit31",
}


def load(path):
    reports, replies, info = {}, [], []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            p = line.split()
            if len(p) >= 6 and p[0] == "N":
                slot, kind, ms, data = int(p[1]), p[2], int(p[3]), bytes.fromhex(p[5])
                if kind == "I":
                    reports.setdefault(slot, []).append((ms, data))
                else:
                    replies.append((slot, kind, ms, data))
            elif line.startswith("#") or line.startswith(">"):
                info.append(line.rstrip())
    return reports, replies, info


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def s16(d, o):
    return struct.unpack_from("<h", d, o)[0]


def stick(d, o):
    return d[o] | ((d[o + 1] & 0x0F) << 8), (d[o + 1] >> 4) | (d[o + 2] << 4)


def summary(slot, reps):
    ms = [m for m, _ in reps]
    gaps = [b - a for a, b in zip(ms, ms[1:])]
    print(f"\n== slot {slot}: {len(reps)} input reports, length {len(reps[0][1])} bytes")
    if gaps:
        print(f"   interval ms: median {st.median(gaps)}, min {min(gaps)}, max {max(gaps)}")
    c0 = int.from_bytes(reps[0][1][0:3], "little")
    c1 = int.from_bytes(reps[-1][1][0:3], "little")
    if ms[-1] > ms[0]:
        print(f"   bytes 0-2 counter: {(c1 - c0) & 0xFFFFFF} over {ms[-1] - ms[0]} ms "
              f"= {((c1 - c0) & 0xFFFFFF) / (ms[-1] - ms[0]):.3f} per ms")
    d = [r for _, r in reps if len(r) >= 0x3C]
    if not d:
        return
    b3 = sorted({r[3] for r in d})
    print(f"   byte 3 values (Bluepad32 battery %): {b3[:12]}{' ...' if len(b3) > 12 else ''}")
    v = [u16(r, 0x1F) for r in d]
    print(f"   u16 @0x1F (doc: battery mV): min {min(v)} max {max(v)} median {st.median(v)}")
    cur = [s16(r, 0x28) for r in d]
    print(f"   s16 @0x28 (doc: current, /100 mA): median {st.median(cur)}")
    t = [s16(r, 0x2E) for r in d]
    print(f"   s16 @0x2E (doc: temp, 25+raw/127 C): median {st.median(t)} -> {25 + st.median(t) / 127:.1f} C")
    print(f"   byte 0x2B as int8 (Bluepad32 temp C): median {st.median([struct.unpack_from('<b', r, 0x2B)[0] for r in d])}")
    ts = [struct.unpack_from("<I", r, 0x2A)[0] for r in d]
    if len(ts) > 2 and ms[-1] > ms[0]:
        rate = ((ts[-1] - ts[0]) & 0xFFFFFFFF) / (ms[-1] - ms[0])
        scale = "16.4 raw per deg/s (SDL 34.8 rad/s case)" if abs(rate - 1000) < 100 else "14.3 raw per deg/s (SDL 40 rad/s case)"
        print(f"   u32 @0x2A (IMU timestamp, SDL): {rate:.1f} ticks per ms -> gyro {scale}")
    for name, o in (("left stick", 0x0A), ("right stick", 0x0D)):
        xs = [stick(r, o)[0] for r in d]
        ys = [stick(r, o)[1] for r in d]
        rest = d[: min(30, len(d))]
        rx = st.median([stick(r, o)[0] for r in rest])
        ry = st.median([stick(r, o)[1] for r in rest])
        print(f"   {name}: x {min(xs)}..{max(xs)} (rest {rx}), y {min(ys)}..{max(ys)} (rest {ry})")
    acc = [[s16(r, 0x30 + 2 * i) for r in d] for i in range(3)]
    gyr = [[s16(r, 0x36 + 2 * i) for r in d] for i in range(3)]
    print("   accel mean (g, 4096/g): " + ", ".join(f"{st.mean(a) / 4096:+.3f}" for a in acc))
    print("   gyro mean / stdev raw: " + ", ".join(f"{st.mean(g):+.1f}/{st.pstdev(g):.1f}" for g in gyr))


def fields(reps):
    d = [r for _, r in reps]
    n = min(len(r) for r in d)
    print("offset: distinct values, min..max")
    for o in range(n):
        vals = {r[o] for r in d}
        if len(vals) > 1:
            print(f"  0x{o:02X}: {len(vals):3d}  {min(vals):02x}..{max(vals):02x}")


def buttons(reps):
    prev = None
    for ms, r in reps:
        w = int.from_bytes(r[4:8], "little")
        if prev is not None and w != prev:
            on = [BUTTONS[i] for i in range(32) if (w >> i) & 1 and not (prev >> i) & 1]
            off = [BUTTONS[i] for i in range(32) if (prev >> i) & 1 and not (w >> i) & 1]
            print(f"  {ms}: " + " ".join([f"+{b}" for b in on] + [f"-{b}" for b in off]))
        prev = w


def spin(reps, t0, t1):
    sel = [(m, r) for m, r in reps if t0 <= m <= t1]
    tot = [0.0, 0.0, 0.0]
    for (ma, ra), (mb, _) in zip(sel, sel[1:]):
        dt = (mb - ma) / 1000.0
        for i in range(3):
            tot[i] += s16(ra, 0x36 + 2 * i) * dt
    print(f"gyro integral (raw * s) over {t0}-{t1} ms: " + ", ".join(f"{x:+.0f}" for x in tot))
    big = max(tot, key=abs)
    print(f"if that was one 360-degree turn: {abs(big) / 360:.2f} raw per deg/s "
          f"(Bluepad32 assumes 14.29, SDL 16.4 or 14.3, docs 133)")


def tilt(reps):
    win, start = [], None
    for ms, r in reps:
        if start is None:
            start = ms
        win.append(r)
        if ms - start >= 1000:
            a = [st.mean(s16(x, 0x30 + 2 * i) for x in win) / 4096 for i in range(3)]
            print(f"  {start}: accel x {a[0]:+.2f} y {a[1]:+.2f} z {a[2]:+.2f} g")
            win, start = [], None


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return
    reports, replies, info = load(argv[1])
    slots = sorted(reports)
    if "--slot" in argv:
        slots = [int(argv[argv.index("--slot") + 1])]
    for line in info:
        if any(k in line for k in ("ready slot", "connected", "disconnected", "spi read", "> ")):
            print(line)
    for s in slots:
        reps = reports[s]
        if "--fields" in argv:
            print(f"\n== slot {s} fields"); fields(reps)
        elif "--buttons" in argv:
            print(f"\n== slot {s} buttons"); buttons(reps)
        elif "--spin" in argv:
            i = argv.index("--spin"); spin(reps, int(argv[i + 1]), int(argv[i + 2]))
        elif "--tilt" in argv:
            print(f"\n== slot {s} tilt"); tilt(reps)
        else:
            summary(s, reps)
    if "--replies" in argv:
        for slot, kind, ms, data in replies:
            print(f"  slot {slot} {kind} {ms}: {data.hex(' ')}")


if __name__ == "__main__":
    main(sys.argv)
