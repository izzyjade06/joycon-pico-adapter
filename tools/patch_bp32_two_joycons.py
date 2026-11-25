"""Bluepad32 Switch 2, two controllers at once (2026-11-25): with link encryption, connecting the second
Joy-Con 2 dropped the first and froze the second (encryption started, never confirmed).
  1. Keep-alive every 12 ms (SDL's rumble cadence) instead of 5 ms; the 5 ms "prevents timeouts" note
     predates link encryption, which is what actually stops the idle drops.
  2. Start encryption on one controller at a time, and never while another Switch 2 controller is still
     being set up.
  3. If encryption is not confirmed within 3 s, disconnect so the controller can come back cleanly.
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


src = sub(src, "#define SW2_KEEPALIVE_MS 5\n", "#define SW2_KEEPALIVE_MS 12\n#define SW2_ENCRYPTION_TIMEOUT_MS 3000\n",
          "keepalive")

src = sub(src, "    bool enc_pending;        ///< joycon-adapter: encryption still to start\n",
          "    bool enc_pending;        ///< joycon-adapter: encryption still to start\n"
          "    bool enc_started;        ///< joycon-adapter: start command accepted, waiting for confirmation\n"
          "    uint32_t enc_start_ms;\n", "state")

src = sub(src, "    uint8_t enc_tries;\n", "    uint16_t enc_tries;\n", "tries width")

src = sub(src,
"""static void sw2_try_link_encryption(uni_hid_device_t* d) {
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
}""",
"""// Connection handle of the controller whose encryption is in flight; one at a time.
static hci_con_handle_t sw2_enc_owner = HCI_CON_HANDLE_INVALID;

// True while another Switch 2 controller is connected but not yet ready, or encrypting.
static bool sw2_other_controller_busy(const uni_hid_device_t* d) {
    if (sw2_enc_owner != HCI_CON_HANDLE_INVALID && sw2_enc_owner != d->conn.handle)
        return true;
    for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++) {
        uni_hid_device_t* o = uni_hid_device_get_instance_for_idx(i);
        if (!o || o == d || !uni_hid_parser_switch2_is_device(o) || o->conn.handle == UNI_BT_CONN_HANDLE_INVALID)
            continue;
        if (get_sw2_instance(o)->state != SW2_STATE_READY)
            return true;
    }
    return false;
}

static void sw2_try_link_encryption(uni_hid_device_t* d) {
    sw2_instance_t* ins = get_sw2_instance(d);
    if (ins->enc_started && btstack_run_loop_get_time_ms() - ins->enc_start_ms > SW2_ENCRYPTION_TIMEOUT_MS) {
        logi("Switch2: link encryption not confirmed in %u ms, disconnecting\\n", SW2_ENCRYPTION_TIMEOUT_MS);
        ins->enc_started = false;
        if (sw2_enc_owner == d->conn.handle)
            sw2_enc_owner = HCI_CON_HANDLE_INVALID;
        uni_hid_device_disconnect(d);
        return;
    }
    if (!ins->enc_pending)
        return;
    if (sw2_other_controller_busy(d)) {
        if (++ins->enc_tries >= 2500) {  // ~30 s at 12 ms
            ins->enc_pending = false;
            logi("Switch2: gave up waiting to start link encryption\\n");
        }
        return;
    }
    uint8_t st = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, ins->enc_key);
    if (st == ERROR_CODE_SUCCESS) {
        ins->enc_pending = false;
        ins->enc_started = true;
        ins->enc_start_ms = btstack_run_loop_get_time_ms();
        sw2_enc_owner = d->conn.handle;
        logi("Switch2: link encryption started (after %u ticks)\\n", ins->enc_tries);
    } else if (++ins->enc_tries >= 2500) {
        ins->enc_pending = false;
        logi("Switch2: link encryption could not be started (status %u)\\n", st);
    }
}""", "try")

# confirmation: clear the in-flight state
src = sub(src,
"""    sw2_instance_t* ins = get_sw2_instance(d);
    ins->paired_from_bond = !ins->needs_pair;
    ins->waiting_encryption = false;""",
"""    sw2_instance_t* ins = get_sw2_instance(d);
    ins->paired_from_bond = !ins->needs_pair;
    ins->waiting_encryption = false;
    ins->enc_started = false;  // joycon-adapter: encryption confirmed
    if (sw2_enc_owner == d->conn.handle)
        sw2_enc_owner = HCI_CON_HANDLE_INVALID;""", "on_encrypted")

c.write_text(src, encoding="utf-8")
print("patched two-controller handling")
