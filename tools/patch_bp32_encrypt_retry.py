"""Bluepad32 Switch 2: retry LE Start Encryption until the controller's command queue takes it.
At SW2_STATE_READY the first attempt returns 0x0C (command disallowed: busy with the LED command and
the first vibration packet). Keep the key and retry from the 5 ms keep-alive tick, up to 200 times (1 s).
"""
import pathlib
import sys

c = pathlib.Path(r"C:\Modding\bluepad32\src\components\bluepad32\parser\uni_hid_parser_switch2.c")
src = c.read_text(encoding="utf-8")


def sub(text, old, new, label):
    n = text.count(old)
    if n != 1:
        sys.exit(f"{label}: expected 1 match, found {n}")
    return text.replace(old, new)


src = sub(src, "    bool ltk_ok;\n",
          "    bool ltk_ok;\n    bool enc_pending;        ///< joycon-adapter: encryption still to start\n"
          "    uint8_t enc_tries;\n    uint8_t enc_key[16];\n", "state")

src = sub(src,
"""    uint8_t st = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, key);
    logi("Switch2: starting link encryption (%s key), status %u\\n", ins->ltk_ok ? "new" : "saved", st);
}""",
"""    memcpy(ins->enc_key, key, 16);
    ins->enc_pending = true;
    ins->enc_tries = 0;
    logi("Switch2: link encryption queued (%s key)\\n", ins->ltk_ok ? "new" : "saved");
}

// Called from the 5 ms keep-alive tick until the command is accepted.
static void sw2_try_link_encryption(uni_hid_device_t* d) {
    sw2_instance_t* ins = get_sw2_instance(d);
    if (!ins->enc_pending)
        return;
    uint8_t st = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, ins->enc_key);
    if (st == ERROR_CODE_SUCCESS) {
        ins->enc_pending = false;
        logi("Switch2: link encryption started (after %u retries)\\n", ins->enc_tries);
    } else if (++ins->enc_tries >= 200) {
        ins->enc_pending = false;
        logi("Switch2: link encryption could not be started (status %u)\\n", st);
    }
}""", "retry")

# call from the keep-alive tick, right before the vibration packet
src = sub(src,
"""    if (ins->raw_rumble_active) {
        sw2_send_motor_packet(d, ins->raw_motor, ins->raw_motor);""",
"""    sw2_try_link_encryption(d);  // joycon-adapter
    if (ins->raw_rumble_active) {
        sw2_send_motor_packet(d, ins->raw_motor, ins->raw_motor);""", "tick")

# the tick is defined before the helpers: forward-declare
src = sub(src, "static void sw2_keepalive_timer_cb(btstack_timer_source_t* ts) {",
          "static void sw2_try_link_encryption(uni_hid_device_t* d);\n\n"
          "static void sw2_keepalive_timer_cb(btstack_timer_source_t* ts) {", "fwd")

c.write_text(src, encoding="utf-8")
print("patched encryption retry")
