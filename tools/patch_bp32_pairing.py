"""Bluepad32 Switch 2: finish the console pairing handshake (joycon2android docs/protocol.md,
"Console pairing handshake"):
  1. 15/01: 00 02 + host address byte-reversed + the same address with its lowest byte minus one
     (Bluepad32 sent the address most-significant byte first, twice).
  2. 15/04: 00 + A1. Reply: status + B1. LTK = A1 xor B1.
  3. 15/02: 00 + A2 (proves the key).
  4. 15/03: 00, then 03/07 with the second address + the reversed LTK, then 03/09 to store it
     (Bluepad32 stopped after 15/03).
Also accept wake advertisements that carry our address in either byte order (first or second address).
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


# state: the derived LTK
src = sub(src, "    uint8_t raw_motor[5];    ///< joycon-adapter: raw 5-byte HD Rumble 2 frame.\n",
          "    uint8_t raw_motor[5];    ///< joycon-adapter: raw 5-byte HD Rumble 2 frame.\n"
          "    uint8_t ltk[16];         ///< joycon-adapter: pairing key, A1 xor B1 (15/04 reply).\n"
          "    bool ltk_ok;\n", "state")

# step 0: little-endian address, second address = lowest byte minus one; steps 4 and 5: 03/07, 03/09
src = sub(src,
"""            buf[0] = 0x00;
            buf[1] = 0x02;
            memcpy(&buf[2], local_addr, 6);
            memcpy(&buf[8], local_addr, 6);
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_SET_MAC, buf, sizeof(buf));
            break;
        }""",
"""            buf[0] = 0x00;
            buf[1] = 0x02;
            // joycon-adapter: byte-reversed (little-endian), then the same address with its lowest byte
            // minus one, as a Switch 2 sends it (joycon2android "Console pairing handshake").
            for (int i = 0; i < 6; i++) {
                buf[2 + i] = local_addr[5 - i];
                buf[8 + i] = local_addr[5 - i];
            }
            buf[8] = (uint8_t)(buf[8] - 1);
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_SET_MAC, buf, sizeof(buf));
            break;
        }""", "set mac")

src = sub(src,
"""        case 3: {
            uint8_t fin[1] = {0x00};
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_FINISH, fin, sizeof(fin));
            break;
        }
        default:
            break;
    }
}""",
"""        case 3: {
            uint8_t fin[1] = {0x00};
            sw2_send_command(d, SW2_CMD_PAIRING, SW2_SUBCMD_PAIR_FINISH, fin, sizeof(fin));
            break;
        }
        case 4: {
            // joycon-adapter: 03/07 = second address (little-endian) + reversed LTK: store the host.
            bd_addr_t local_addr = {0};
            gap_local_bd_addr(local_addr);
            uint8_t buf[22];
            for (int i = 0; i < 6; i++)
                buf[i] = local_addr[5 - i];
            buf[0] = (uint8_t)(buf[0] - 1);
            for (int i = 0; i < 16; i++)
                buf[6 + i] = ins->ltk[15 - i];
            logi("Switch2: storing host (03/07), ltk %s\\n", ins->ltk_ok ? "derived" : "MISSING");
            sw2_send_command(d, 0x03, 0x07, buf, sizeof(buf));
            break;
        }
        case 5:
            sw2_send_command(d, 0x03, 0x09, NULL, 0);  // joycon-adapter: commit the stored host
            break;
        default:
            break;
    }
}""", "steps 4-5")

# capture B1 from the 15/04 reply and run 6 pairing steps
src = sub(src,
"""        case SW2_STATE_PAIRING:
            ins->pairing_step++;
            if (ins->pairing_step < 4) {""",
"""        case SW2_STATE_PAIRING:
            // joycon-adapter: the 15/04 reply carries B1 after an 8-byte header and a status byte.
            if (ins->pairing_step == 1 && value && value_len >= 9 + 16 && value[0] == SW2_CMD_PAIRING &&
                value[3] == SW2_SUBCMD_PAIR_LTK1) {
                for (int i = 0; i < 16; i++)
                    ins->ltk[i] = (uint8_t)(sw2_ltk1[1 + i] ^ value[9 + i]);
                ins->ltk_ok = true;
            }
            ins->pairing_step++;
            if (ins->pairing_step < 6) {""", "advance")

# wake advertisements: accept our address in either byte order, first or second address
src = sub(src,
"""        if (memcmp(local_addr, zero_addr, 6) != 0 && memcmp(reconnect_mac, local_addr, 6) != 0) {
            return false;
        }""",
"""        bool ours = memcmp(local_addr, zero_addr, 6) == 0 || memcmp(reconnect_mac, local_addr, 6) == 0;
        if (!ours) {
            // joycon-adapter: the field is little-endian, and may carry the second address (lowest byte - 1).
            uint8_t le[6];
            for (int i = 0; i < 6; i++)
                le[i] = local_addr[5 - i];
            ours = memcmp(reconnect_mac, le, 6) == 0;
            le[0] = (uint8_t)(le[0] - 1);
            ours = ours || memcmp(reconnect_mac, le, 6) == 0;
            if (!ours)
                logi("Switch2: wake advertisement for another host %02x:%02x:%02x:%02x:%02x:%02x\\n", reconnect_mac[0],
                     reconnect_mac[1], reconnect_mac[2], reconnect_mac[3], reconnect_mac[4], reconnect_mac[5]);
            else
                logi("Switch2: wake advertisement for us\\n");
        }
        if (!ours) {
            return false;
        }""", "advert")

c.write_text(src, encoding="utf-8")
print("patched pairing")
