"""Bluepad32 Switch 2: encrypt the link with the pairing key, and remember the key per controller.
Found 2026-11-25 on a real Joy-Con 2 (R): without link encryption the controller drops the link
after 15 s - 4 min idle (reason 0x08); with LE Start Encryption (rand 0, ediv 0, LTK = A1 xor B1,
bytes as derived) it accepted ("Connection encrypted: 1") and stayed up 8+ minutes idle.
Keys are kept in BTstack's TLV store (flash) under tags 'JC2'0..7, so wake-up reconnects encrypt too.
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


src = sub(src, "#include <btstack.h>\n", "#include <btstack.h>\n#include \"btstack_tlv.h\"\n", "include")

helpers = r'''
// ---- joycon-adapter: link encryption with the pairing key ------------------------------
#define SW2_KEY_SLOTS 8
#define SW2_KEY_TAG(i) ((uint32_t)(('J' << 24) | ('C' << 16) | ('2' << 8) | ('0' + (i))))

typedef struct {
    uint8_t addr[6];
    uint8_t ltk[16];
} sw2_saved_key_t;

static bool sw2_tlv(const btstack_tlv_t** impl, void** ctx) {
    btstack_tlv_get_instance(impl, ctx);
    return *impl != NULL;
}

static int sw2_key_find(const uint8_t addr[6], sw2_saved_key_t* out) {
    const btstack_tlv_t* impl;
    void* ctx;
    if (!sw2_tlv(&impl, &ctx))
        return -1;
    for (int i = 0; i < SW2_KEY_SLOTS; i++) {
        sw2_saved_key_t k;
        if (impl->get_tag(ctx, SW2_KEY_TAG(i), (uint8_t*)&k, sizeof k) == (int)sizeof k &&
            memcmp(k.addr, addr, 6) == 0) {
            if (out)
                *out = k;
            return i;
        }
    }
    return -1;
}

static void sw2_key_save(const uint8_t addr[6], const uint8_t ltk[16]) {
    const btstack_tlv_t* impl;
    void* ctx;
    if (!sw2_tlv(&impl, &ctx))
        return;
    int slot = sw2_key_find(addr, NULL);
    if (slot < 0) {
        for (int i = 0; i < SW2_KEY_SLOTS && slot < 0; i++) {
            sw2_saved_key_t k;
            if (impl->get_tag(ctx, SW2_KEY_TAG(i), (uint8_t*)&k, sizeof k) != (int)sizeof k)
                slot = i;
        }
    }
    if (slot < 0)
        slot = 0;  // all full: overwrite the first
    sw2_saved_key_t k;
    memcpy(k.addr, addr, 6);
    memcpy(k.ltk, ltk, 16);
    impl->store_tag(ctx, SW2_KEY_TAG(slot), (const uint8_t*)&k, sizeof k);
    logi("Switch2: pairing key saved (slot %d)\n", slot);
}

static void sw2_start_link_encryption(uni_hid_device_t* d) {
    sw2_instance_t* ins = get_sw2_instance(d);
    uint8_t key[16];
    if (ins->ltk_ok) {
        memcpy(key, ins->ltk, 16);
        sw2_key_save(d->conn.btaddr, key);
    } else {
        sw2_saved_key_t k;
        if (sw2_key_find(d->conn.btaddr, &k) < 0) {
            logi("Switch2: no saved pairing key for this controller; hold SYNC to pair\n");
            return;
        }
        memcpy(key, k.ltk, 16);
    }
    uint8_t st = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, key);
    logi("Switch2: starting link encryption (%s key), status %u\n", ins->ltk_ok ? "new" : "saved", st);
}

static void sw2_advance_command_state(uni_hid_device_t* d, const uint8_t* value, uint16_t value_len) {'''

src = sub(src, "\nstatic void sw2_advance_command_state(uni_hid_device_t* d, const uint8_t* value, uint16_t value_len) {", helpers, "helpers")
# the forward declaration line also matches "static void sw2_advance_command_state(" - check we hit the definition
if "sw2_start_link_encryption" not in src:
    sys.exit("helpers not inserted")

src = sub(src,
"""                sw2_send_vibration_packet(d, 0, 0);
                sw2_start_keepalive_timer(d);
            }
            break;""",
"""                sw2_send_vibration_packet(d, 0, 0);
                sw2_start_keepalive_timer(d);
                sw2_start_link_encryption(d);  // joycon-adapter: without it the controller drops idle links
            }
            break;""", "ready")

c.write_text(src, encoding="utf-8")
print("patched encryption")
