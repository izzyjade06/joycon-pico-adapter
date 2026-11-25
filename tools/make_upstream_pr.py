"""Builds the upstream Bluepad32 PR version of the Switch 2 fixes on a clean checkout (origin/main):
C:\\Modding\\bluepad32-pr\\src\\components\\bluepad32\\parser\\uni_hid_parser_switch2.c
Only the fixes; none of the joycon-adapter hooks."""
import pathlib
import sys

c = pathlib.Path(r"C:\Modding\bluepad32-pr\src\components\bluepad32\parser\uni_hid_parser_switch2.c")
src = c.read_text(encoding="utf-8")


def sub(old, new, label, count=1):
    global src
    n = src.count(old)
    if n != count:
        sys.exit(f"{label}: expected {count} match(es), found {n}")
    src = src.replace(old, new)


# --- includes -------------------------------------------------------------------------------------
sub("#include <btstack.h>\n", "#include <btstack.h>\n#include <btstack_tlv.h>\n", "include")

# --- defines --------------------------------------------------------------------------------------
sub("#define SW2_KEEPALIVE_MS 5\n",
    "#define SW2_KEEPALIVE_MS 12\n"
    "// LE link encryption (see sw2_try_link_encryption): wait this long for HCI_EVENT_ENCRYPTION_CHANGE.\n"
    "#define SW2_ENCRYPTION_TIMEOUT_MS 3000\n"
    "// Keep-alive ticks to keep retrying LE Start Encryption while the controller queue is busy (~30 s).\n"
    "#define SW2_ENCRYPTION_MAX_TRIES 2500\n"
    "// Saved pairing keys (address + LTK) in BTstack TLV, tags 'SW2K' + slot.\n"
    "#define SW2_KEY_SLOTS 8\n"
    "#define SW2_KEY_TAG(slot) ((uint32_t)(('S' << 24) | ('W' << 16) | ('2' << 8) | ('K' + (slot))))\n",
    "keepalive define")

sub("#define SW2_SUBCMD_PAIR_LTK1 0x04\n",
    "#define SW2_SUBCMD_PAIR_LTK1 0x04\n"
    "// Stores the paired host on the controller (what a Switch 2 sends after the 0x15 handshake).\n"
    "#define SW2_CMD_HOST 0x03\n"
    "#define SW2_SUBCMD_HOST_STORE 0x07\n"
    "#define SW2_SUBCMD_HOST_COMMIT 0x09\n"
    "#define SW2_PAIRING_STEPS 6\n",
    "pairing defines")

# --- state ----------------------------------------------------------------------------------------
sub("    uint8_t rumble_strong;\n",
    "    uint8_t rumble_strong;\n"
    "    bool ltk_valid;     ///< `ltk` holds this controller's key (from pairing or the TLV store).\n"
    "    bool ltk_new;       ///< `ltk` was derived in this connection's pairing and still needs saving.\n"
    "    bool enc_pending;   ///< LE Start Encryption still to be sent.\n"
    "    bool enc_started;   ///< LE Start Encryption accepted; waiting for HCI_EVENT_ENCRYPTION_CHANGE.\n"
    "    uint16_t enc_tries; ///< Keep-alive ticks spent waiting to send LE Start Encryption.\n"
    "    uint32_t enc_start_ms;\n"
    "    uint8_t ltk[16];    ///< Pairing LTK = A1 xor B1 (subcommand 0x04 request and reply).\n",
    "state")

# --- file-scope static: the controller whose encryption is in flight --------------------------------
sub("static const uint8_t sw2_init_p03_0d[]",
    "// Connection handle whose LE encryption is in flight: one controller at a time, so a second\n"
    "// controller's setup cannot starve the first link.\n"
    "static hci_con_handle_t sw2_enc_owner = HCI_CON_HANDLE_INVALID;\n\n"
    "static const uint8_t sw2_init_p03_0d[]",
    "owner")

# --- helpers above the keep-alive callback ----------------------------------------------------------
helpers = r'''// Finds the saved pairing key for `addr` in the BTstack TLV store. Returns its slot, or -1.
static int sw2_key_find(const bd_addr_t addr, uint8_t ltk_out[16]) {
    const btstack_tlv_t* tlv_impl = NULL;
    void* tlv_context = NULL;
    btstack_tlv_get_instance(&tlv_impl, &tlv_context);
    if (!tlv_impl)
        return -1;
    for (int slot = 0; slot < SW2_KEY_SLOTS; slot++) {
        uint8_t rec[6 + 16];
        if (tlv_impl->get_tag(tlv_context, SW2_KEY_TAG(slot), rec, sizeof(rec)) != (int)sizeof(rec))
            continue;
        if (memcmp(rec, addr, 6) != 0)
            continue;
        if (ltk_out)
            memcpy(ltk_out, &rec[6], 16);
        return slot;
    }
    return -1;
}

// Saves (or replaces) the pairing key for `addr` in the BTstack TLV store.
static void sw2_key_save(const bd_addr_t addr, const uint8_t ltk[16]) {
    const btstack_tlv_t* tlv_impl = NULL;
    void* tlv_context = NULL;
    btstack_tlv_get_instance(&tlv_impl, &tlv_context);
    if (!tlv_impl)
        return;
    int slot = sw2_key_find(addr, NULL);
    for (int i = 0; i < SW2_KEY_SLOTS && slot < 0; i++) {
        uint8_t rec[6 + 16];
        if (tlv_impl->get_tag(tlv_context, SW2_KEY_TAG(i), rec, sizeof(rec)) != (int)sizeof(rec))
            slot = i;
    }
    if (slot < 0)
        slot = 0;
    uint8_t rec[6 + 16];
    memcpy(rec, addr, 6);
    memcpy(&rec[6], ltk, 16);
    int err = tlv_impl->store_tag(tlv_context, SW2_KEY_TAG(slot), rec, sizeof(rec));
    if (err != 0)
        loge("Switch2: could not save pairing key (err=%d)\n", err);
}

// True while another Switch 2 controller is encrypting or still being set up. Starting encryption
// then makes the first link miss its supervision timeout on CYW43 (two Joy-Con 2, Pico 2 W).
static bool sw2_other_controller_busy(const uni_hid_device_t* d) {
    if (sw2_enc_owner != HCI_CON_HANDLE_INVALID && sw2_enc_owner != d->conn.handle)
        return true;
    for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++) {
        uni_hid_device_t* other = uni_hid_device_get_instance_for_idx(i);
        if (!other || other == d || !uni_hid_parser_switch2_is_device(other))
            continue;
        if (other->conn.handle == UNI_BT_CONN_HANDLE_INVALID)
            continue;
        if (get_sw2_instance(other)->state != SW2_STATE_READY)
            return true;
    }
    return false;
}

// Called from every keep-alive tick: sends LE Start Encryption once the controller queue and the
// other controllers allow it, and drops the link if encryption is never confirmed.
static void sw2_try_link_encryption(uni_hid_device_t* d) {
    sw2_instance_t* ins = get_sw2_instance(d);
    if (ins->enc_started && btstack_run_loop_get_time_ms() - ins->enc_start_ms > SW2_ENCRYPTION_TIMEOUT_MS) {
        logi("Switch2: link encryption not confirmed after %d ms, disconnecting\n", SW2_ENCRYPTION_TIMEOUT_MS);
        ins->enc_started = false;
        if (sw2_enc_owner == d->conn.handle)
            sw2_enc_owner = HCI_CON_HANDLE_INVALID;
        uni_hid_device_disconnect(d);
        return;
    }
    if (!ins->enc_pending)
        return;
    if (++ins->enc_tries >= SW2_ENCRYPTION_MAX_TRIES) {
        ins->enc_pending = false;
        logi("Switch2: could not start link encryption\n");
        return;
    }
    if (sw2_other_controller_busy(d))
        return;
    // rand = 0, ediv = 0, LTK as derived (A1 xor B1, byte for byte).
    uint8_t status = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, ins->ltk);
    if (status != ERROR_CODE_SUCCESS)
        return;  // usually 0x0C while LED/vibration packets are queued: retry next tick
    ins->enc_pending = false;
    ins->enc_started = true;
    ins->enc_start_ms = btstack_run_loop_get_time_ms();
    sw2_enc_owner = d->conn.handle;
}

// Switch 2 controllers drop an unencrypted link after a while (reason 0x08, 15 s to 4 min idle) and do
// not wake for a host they have not seen encrypt. Encrypt with the pairing key, saving a new key
// first; a reconnect uses the saved one.
static void sw2_start_link_encryption(uni_hid_device_t* d) {
    sw2_instance_t* ins = get_sw2_instance(d);
    if (ins->ltk_new) {
        sw2_key_save(d->conn.btaddr, ins->ltk);
        ins->ltk_new = false;
    } else if (!ins->ltk_valid) {
        ins->ltk_valid = sw2_key_find(d->conn.btaddr, ins->ltk) >= 0;
    }
    if (!ins->ltk_valid) {
        logi("Switch2: no pairing key for %s; press SYNC to pair\n", bd_addr_to_str(d->conn.btaddr));
        return;
    }
    ins->enc_pending = true;
    ins->enc_tries = 0;
}

static void sw2_keepalive_timer_cb(btstack_timer_source_t* ts) {'''
sub("static void sw2_keepalive_timer_cb(btstack_timer_source_t* ts) {", helpers, "helpers")

sub("    sw2_send_vibration_packet(d, weak, strong);\n\n    btstack_run_loop_set_timer_context(&ins->keepalive_timer, d);",
    "    sw2_try_link_encryption(d);\n    sw2_send_vibration_packet(d, weak, strong);\n\n"
    "    btstack_run_loop_set_timer_context(&ins->keepalive_timer, d);", "keepalive call")

# --- pairing steps ----------------------------------------------------------------------------------
sub("""            buf[0] = 0x00;
            buf[1] = 0x02;
            memcpy(&buf[2], local_addr, 6);
            memcpy(&buf[8], local_addr, 6);
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_SET_MAC, buf, sizeof(buf));""",
"""            buf[0] = 0x00;
            buf[1] = 0x02;
            // As a Switch 2 sends it: the host address little-endian, then the same address with its
            // lowest byte minus one.
            for (int i = 0; i < 6; i++) {
                buf[2 + i] = local_addr[5 - i];
                buf[8 + i] = local_addr[5 - i];
            }
            buf[8] = (uint8_t)(buf[8] - 1);
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_SET_MAC, buf, sizeof(buf));""", "set mac")

sub("""            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_FINISH, fin, sizeof(fin));
            break;
        }
        default:""",
"""            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_FINISH, fin, sizeof(fin));
            break;
        }
        case 4: {
            // Store the host: the second address (little-endian) + the byte-reversed LTK.
            bd_addr_t local_addr = {0};
            gap_local_bd_addr(local_addr);
            uint8_t buf[6 + 16];
            for (int i = 0; i < 6; i++)
                buf[i] = local_addr[5 - i];
            buf[0] = (uint8_t)(buf[0] - 1);
            for (int i = 0; i < 16; i++)
                buf[6 + i] = ins->ltk[15 - i];
            sw2_send_command(d, SW2_CMD_HOST, SW2_SUBCMD_HOST_STORE, buf, sizeof(buf));
            break;
        }
        case 5:
            sw2_send_command(d, SW2_CMD_HOST, SW2_SUBCMD_HOST_COMMIT, NULL, 0);
            break;
        default:""", "steps 4-5")

sub("""        case SW2_STATE_PAIRING:
            ins->pairing_step++;
            if (ins->pairing_step < 4) {""",
"""        case SW2_STATE_PAIRING:
            // The 0x04 reply carries B1 after the 8-byte header and a status byte: LTK = A1 xor B1.
            if (ins->pairing_step == 1 && value && value_len >= 9 + 16 && value[0] == SW2_CMD_PAIRING &&
                value[3] == SW2_SUBCMD_PAIR_LTK1) {
                for (int i = 0; i < 16; i++)
                    ins->ltk[i] = (uint8_t)(sw2_ltk1[1 + i] ^ value[9 + i]);
                ins->ltk_valid = true;
                ins->ltk_new = true;
            }
            ins->pairing_step++;
            if (ins->pairing_step < SW2_PAIRING_STEPS) {""", "advance")

# --- wake advertisements: the stored host address is little-endian (first or second address) -----------
sub("""        if (memcmp(local_addr, zero_addr, 6) != 0 && memcmp(reconnect_mac, local_addr, 6) != 0) {
            return false;
        }""",
"""        if (memcmp(local_addr, zero_addr, 6) != 0) {
            // The controller advertises the host address it stored in the pairing step:
            // little-endian, possibly the second address (lowest byte minus one).
            uint8_t host_le[6];
            for (int i = 0; i < 6; i++)
                host_le[i] = local_addr[5 - i];
            bool ours = memcmp(reconnect_mac, host_le, 6) == 0 || memcmp(reconnect_mac, local_addr, 6) == 0;
            host_le[0] = (uint8_t)(host_le[0] - 1);
            ours = ours || memcmp(reconnect_mac, host_le, 6) == 0;
            if (!ours)
                return false;
        }""", "advert")

sub("""    gap_stop_scan();
    gap_connect(addr, (bd_addr_type_t)addr_type);""",
"""    gap_stop_scan();
    // Start on the 15 ms interval the link keeps once ready, with a short initiator window, so
    // connecting a second controller does not starve the first.
    gap_set_connection_parameters(0x0060, 0x0018, 12, 12, 0, 400, 0, 0);
    gap_connect(addr, (bd_addr_type_t)addr_type);""", "connect params")

# --- 15 ms everywhere -------------------------------------------------------------------------------
sub("gap_update_connection_parameters(d->conn.handle, 6, 6, 0, 400);",
    "gap_update_connection_parameters(d->conn.handle, 12, 12, 0, 400);", "15 ms", count=2)
sub("    //   - conn_interval_min:   6 * 1.25 ms = 7.5 ms\n", "    //   - conn_interval_min:   12 * 1.25 ms = 15 ms\n", "doc min")
sub("    //   - conn_interval_max:   6 * 1.25 ms = 7.5 ms\n", "    //   - conn_interval_max:   12 * 1.25 ms = 15 ms\n", "doc max")

# --- start encryption when ready; confirmation; cleanup -----------------------------------------------
sub("""                sw2_send_vibration_packet(d, 0, 0);
                sw2_start_keepalive_timer(d);
            }
            break;""",
"""                sw2_send_vibration_packet(d, 0, 0);
                sw2_start_keepalive_timer(d);
                sw2_start_link_encryption(d);
            }
            break;""", "ready")

sub("""    ins->paired_from_bond = !ins->needs_pair;
    ins->waiting_encryption = false;""",
"""    ins->paired_from_bond = !ins->needs_pair;
    ins->waiting_encryption = false;
    ins->enc_started = false;
    if (sw2_enc_owner == d->conn.handle)
        sw2_enc_owner = HCI_CON_HANDLE_INVALID;""", "on_encrypted")

sub("""    ins->rumble_active = false;
    ins->state = SW2_STATE_DISCONNECTED;""",
"""    ins->rumble_active = false;
    if (sw2_enc_owner == d->conn.handle)
        sw2_enc_owner = HCI_CON_HANDLE_INVALID;
    ins->enc_pending = false;
    ins->enc_started = false;
    ins->state = SW2_STATE_DISCONNECTED;""", "deinit")

c.write_text(src, encoding="utf-8")
print("upstream PR version written")
