"""Second pass on the upstream PR checkout: restore BTstack's connection defaults once a Switch 2 link
is up (so other BLE devices are unaffected), and update the keep-alive / interval comments."""
import pathlib
import sys

root = pathlib.Path(r"C:\Modding\bluepad32-pr\src\components\bluepad32")
p2 = root / "parser" / "uni_hid_parser_switch2.c"
le = root / "bt" / "uni_bt_le.c"


def sub(src, old, new, label, count=1):
    n = src.count(old)
    if n != count:
        sys.exit(f"{label}: expected {count}, found {n}")
    return src.replace(old, new)


s = p2.read_text(encoding="utf-8")
s = sub(s, "Must be written every ~5 ms (`SW2_KEEPALIVE_MS`) once",
        "Must be written every ~12 ms (`SW2_KEEPALIVE_MS`) once", "doc 22")
s = sub(s, "(conn params, LEDs, 5 ms keepalive,", "(conn params, LEDs, 12 ms keepalive,", "doc 40")
s = sub(s, "Streaming 63-byte input notifications + 5 ms keepalive active.",
        "Streaming 63-byte input notifications + 12 ms keepalive active.", "doc 151")
s = sub(s, "// Switch 2 controllers require a periodic ~5 ms packet on vibration_handle (0x0012) to",
        "// Switch 2 controllers expect a periodic packet on vibration_handle (0x0012), as SDL sends every 12 ms, to",
        "doc 684")
s = sub(s, "inside each 5 ms keepalive tick", "inside each keepalive tick", "doc 686")
s = sub(s, "without mutating BTstack's global defaults for other BLE devices) to the minimum 7.5 ms\n"
           "    // interval with 0 peripheral latency",
        "without mutating BTstack's global defaults for other BLE devices) to a 15 ms interval, which\n"
        "    // leaves room for a second controller, with 0 peripheral latency", "doc 1546")
s = sub(s, """    // Start on the 15 ms interval the link keeps once ready, with a short initiator window, so
    // connecting a second controller does not starve the first.
    gap_set_connection_parameters(0x0060, 0x0018, 12, 12, 0, 400, 0, 0);""",
"""    // Start on the 15 ms interval the link keeps once ready, with a short initiator window, so
    // connecting a second controller does not starve the first. uni_bt_le restores BTstack's
    // defaults once the connection completes.
    gap_set_connection_parameters(0x0060, 0x0018, 12, 12, 0, 400, 0, 0);""", "connect comment")
p2.write_text(s, encoding="utf-8")

t = le.read_text(encoding="utf-8")
t = sub(t, """            if (uni_hid_parser_switch2_is_device(device)) {
                // If the controller advertised in active sync-button pairing mode, purge any""",
"""            if (uni_hid_parser_switch2_is_device(device)) {
                // uni_bt_le_switch2_handle_advertisement() set Switch 2 connection parameters for
                // this connection; put BTstack's defaults back for other BLE devices.
                gap_set_connection_parameters(0x0060, 0x0030, 0x0008, 0x0018, 4, 0x0048, 0, 0);
                // If the controller advertised in active sync-button pairing mode, purge any""", "restore")
le.write_text(t, encoding="utf-8")
print("second pass done")
