"""Third pass on the upstream PR: sw2_instance_t must stay < HID_DEVICE_MAX_PARSER_DATA (256) on 64-bit
hosts (CI failed). Move the encryption state into a static per-device-slot table."""
import pathlib
import re
import sys

p = pathlib.Path(r"C:\Modding\bluepad32-pr\src\components\bluepad32\parser\uni_hid_parser_switch2.c")
s = p.read_text(encoding="utf-8")


def sub(old, new, label, count=1):
    global s
    n = s.count(old)
    if n != count:
        sys.exit(f"{label}: expected {count}, found {n}")
    s = s.replace(old, new)


# 1. remove the fields from sw2_instance_t (whatever clang-format did to the comment alignment)
m = re.search(r"    bool ltk_valid;.*?\n    uint8_t ltk\[16\];[^\n]*\n", s, re.S)
if not m:
    sys.exit("fields block not found")
s = s[:m.start()] + s[m.end():]

# 2. the static table, next to sw2_enc_owner
sub("static hci_con_handle_t sw2_enc_owner = HCI_CON_HANDLE_INVALID;\n",
    "static hci_con_handle_t sw2_enc_owner = HCI_CON_HANDLE_INVALID;\n\n"
    "// Pairing key and link-encryption state per device slot, kept out of sw2_instance_t so that it\n"
    "// stays within HID_DEVICE_MAX_PARSER_DATA on 64-bit hosts.\n"
    "typedef struct {\n"
    "    bool ltk_valid;          ///< `ltk` holds this controller's key (from pairing or the TLV store).\n"
    "    bool ltk_new;            ///< `ltk` was derived in this connection's pairing and needs saving.\n"
    "    bool pending;            ///< LE Start Encryption still to be sent.\n"
    "    bool started;            ///< LE Start Encryption accepted; waiting for the encryption change.\n"
    "    uint16_t tries;          ///< Keep-alive ticks spent waiting to send LE Start Encryption.\n"
    "    uint32_t start_ms;       ///< When LE Start Encryption was accepted.\n"
    "    uint8_t ltk[16];         ///< Pairing LTK = A1 xor B1 (subcommand 0x04 request and reply).\n"
    "} sw2_enc_state_t;\n\n"
    "static sw2_enc_state_t sw2_enc_states[CONFIG_BLUEPAD32_MAX_DEVICES];\n", "table")

# 3. accessor, right before the first helper that needs it
sub("// Finds the saved pairing key for `addr` in the BTstack TLV store. Returns its slot, or -1.\n",
    "static sw2_enc_state_t* get_sw2_enc_state(const uni_hid_device_t* d) {\n"
    "    int32_t idx = uni_hid_device_get_idx_for_instance(d);\n"
    "    if (idx < 0 || idx >= CONFIG_BLUEPAD32_MAX_DEVICES)\n"
    "        return NULL;\n"
    "    return &sw2_enc_states[idx];\n"
    "}\n\n"
    "// Finds the saved pairing key for `addr` in the BTstack TLV store. Returns its slot, or -1.\n", "accessor")

# 4. rewrite users of ins->enc_* / ins->ltk*
renames = [("ins->ltk_valid", "enc->ltk_valid"), ("ins->ltk_new", "enc->ltk_new"), ("ins->enc_pending", "enc->pending"),
           ("ins->enc_started", "enc->started"), ("ins->enc_tries", "enc->tries"), ("ins->enc_start_ms", "enc->start_ms"),
           ("ins->ltk", "enc->ltk")]
for a, b in renames:
    s = s.replace(a, b)

# each function using enc-> needs `enc`; insert after its `sw2_instance_t* ins = get_sw2_instance(d);`
funcs = ["static void sw2_try_link_encryption(uni_hid_device_t* d) {",
         "static void sw2_start_link_encryption(uni_hid_device_t* d) {",
         "static void sw2_send_pairing_step(uni_hid_device_t* d) {",
         "static void sw2_advance_command_state(uni_hid_device_t* d, const uint8_t* value, uint16_t value_len) {",
         "void uni_hid_parser_switch2_on_encrypted(struct uni_hid_device_s* d) {",
         "void uni_hid_parser_switch2_deinit(struct uni_hid_device_s* d) {"]
for f in funcs:
    i = s.find(f)
    if i < 0:
        sys.exit("function not found: " + f)
    j = s.find("    sw2_instance_t* ins = get_sw2_instance(d);\n", i)
    if j < 0 or j - i > 300:
        sys.exit("ins line not found in " + f)
    j += len("    sw2_instance_t* ins = get_sw2_instance(d);\n")
    guard = "    sw2_enc_state_t* enc = get_sw2_enc_state(d);\n"
    if f.startswith("static void sw2_send_pairing_step") or f.startswith("static void sw2_advance_command_state"):
        guard += "    if (!enc)\n        return;\n"
    elif f.startswith("void uni_hid_parser_switch2_on_encrypted") or f.startswith("void uni_hid_parser_switch2_deinit"):
        pass  # guarded at the use sites below
    else:
        guard += "    if (!enc)\n        return;\n"
    s = s[:j] + guard + s[j:]

# on_encrypted / deinit: guard the single uses
sub("    enc->started = false;\n    if (sw2_enc_owner == d->conn.handle)\n        sw2_enc_owner = HCI_CON_HANDLE_INVALID;\n    if (ins->state == SW2_STATE_IDLE)",
    "    if (enc)\n        enc->started = false;\n    if (sw2_enc_owner == d->conn.handle)\n        sw2_enc_owner = HCI_CON_HANDLE_INVALID;\n    if (ins->state == SW2_STATE_IDLE)",
    "on_encrypted guard")
sub("    enc->pending = false;\n    enc->started = false;\n    ins->state = SW2_STATE_DISCONNECTED;",
    "    if (enc)\n        memset(enc, 0, sizeof(*enc));\n    ins->state = SW2_STATE_DISCONNECTED;", "deinit guard")

# the busy check reads other devices' ins->state only (unchanged). New connections start clean: reset in setup
sub("void uni_hid_parser_switch2_setup(struct uni_hid_device_s* d) {\n    if (!d)\n        return;\n",
    "void uni_hid_parser_switch2_setup(struct uni_hid_device_s* d) {\n    if (!d)\n        return;\n"
    "    sw2_enc_state_t* enc = get_sw2_enc_state(d);\n    if (enc)\n        memset(enc, 0, sizeof(*enc));\n",
    "setup reset")

if "ins->enc" in s or "ins->ltk" in s:
    sys.exit("leftover ins->enc/ltk references")
p.write_text(s, encoding="utf-8")
print("third pass done")
