"""Bluepad32 Switch 2: one 15 ms connection interval for every link, set before connecting.
2026-11-25: with one Joy-Con 2 connected at 7.5 ms (and encrypted), connecting a second one starved the
first until its 4 s supervision timeout. New connections used BTstack's defaults (10-30 ms, latency 4,
720 ms timeout, 30 ms initiator window) and were moved to 7.5 ms once ready.
"""
import pathlib
import sys

c = pathlib.Path(r"C:\Modding\bluepad32\src\components\bluepad32\parser\uni_hid_parser_switch2.c")
src = c.read_text(encoding="utf-8")

old_update = "gap_update_connection_parameters(d->conn.handle, 6, 6, 0, 400);"
n = src.count(old_update)
print("7.5 ms updates found:", n)
if n == 0:
    sys.exit("no 7.5 ms updates")
src = src.replace(old_update, "gap_update_connection_parameters(d->conn.handle, 12, 12, 0, 400);  // 15 ms")

old_connect = "    gap_stop_scan();\n    gap_connect(addr, (bd_addr_type_t)addr_type);"
if src.count(old_connect) != 1:
    sys.exit("connect anchor not unique")
src = src.replace(old_connect,
"""    gap_stop_scan();
    // joycon-adapter: start every Switch 2 link on the 15 ms interval it keeps once ready, with a short
    // initiator window, so connecting a second controller does not starve the first.
    gap_set_connection_parameters(0x0060, 0x0018, 12, 12, 0, 400, 0, 0);
    gap_connect(addr, (bd_addr_type_t)addr_type);""")

c.write_text(src, encoding="utf-8")
print("patched connection parameters")
