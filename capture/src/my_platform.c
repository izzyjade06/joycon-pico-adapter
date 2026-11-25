// Joy-Con 2 capture firmware for the Pico 2 W (Bluepad32 custom platform).
// Prints every raw Joy-Con 2 notification over USB serial and accepts typed commands,
// so the protocol can be measured on real controllers. Commands (one per line):
//   help                          list commands
//   list                          connected devices and their slots
//   every <n>                     print every n-th input report (1 = all, 0 = none); default 1
//   spi <slot> <byte2> <addr> <len>   SPI flash read, e.g. "spi 0 0 13000 40"  (hex addr/len)
//   cmd <slot> <cmd> <byte2> <sub> [payload hex bytes...]   raw framed command (all hex)
//   rum <slot> <hf> <ha> <lf> <la>    raw HD Rumble 2 frame (hex: 10-bit freqs, 10-bit amps)
//   rum <slot> off                stop raw rumble
//   led <slot> <mask>             player LEDs (hex 0-f)
//   bye <slot>                    disconnect (the Joy-Con goes to sleep)
//   keys                          list stored pairings;  keys del   forget them all
// Output lines:
//   N <slot> <kind> <ms> <len> <hex>   kind: I input, C command reply, O other
//   # ...                              information

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <btstack_run_loop.h>
#include <pico/cyw43_arch.h>
#include <pico/stdlib.h>
#include <uni.h>

#include "parser/uni_hid_parser_switch2.h"
#include <btstack.h>
#include "sdkconfig.h"

#ifndef CONFIG_BLUEPAD32_PLATFORM_CUSTOM
#error "Pico W must use BLUEPAD32_PLATFORM_CUSTOM"
#endif

static uint32_t g_every = 1;
static uint32_t g_input_count[CONFIG_BLUEPAD32_MAX_DEVICES];
static btstack_timer_source_t g_cmd_timer;
static char g_line[160];
static size_t g_line_len;

static const char* type_name(const uni_hid_device_t* d) {
    switch (d->product_id) {
        case UNI_SW2_JOYCON_L_PID:
            return "JoyCon2-L";
        case UNI_SW2_JOYCON_R_PID:
            return "JoyCon2-R";
        case UNI_SW2_PRO_PID:
            return "Pro2";
        default:
            return "other";
    }
}

static void print_hex_line(char tag, int slot, char kind, const uint8_t* v, uint16_t len) {
    static const char hexd[] = "0123456789abcdef";
    char buf[16 + 2 * 256 + 4];
    int n = snprintf(buf, sizeof(buf), "%c %d %c %lu %u ", tag, slot, kind,
                     (unsigned long)btstack_run_loop_get_time_ms(), len);
    for (uint16_t i = 0; i < len && n < (int)sizeof(buf) - 3; i++) {
        buf[n++] = hexd[v[i] >> 4];
        buf[n++] = hexd[v[i] & 0x0f];
    }
    buf[n++] = '\n';
    buf[n] = 0;
    fputs(buf, stdout);
}

// Called by the patched Bluepad32 parser for every Switch 2 notification.
void uni_hid_parser_switch2_raw_notify_hook(uni_hid_device_t* d, uint8_t kind, const uint8_t* value, uint16_t len) {
    int slot = uni_hid_device_get_idx_for_instance(d);
    if (kind == 0) {
        if (slot < 0 || slot >= CONFIG_BLUEPAD32_MAX_DEVICES || g_every == 0)
            return;
        if ((g_input_count[slot]++ % g_every) != 0)
            return;
        print_hex_line('N', slot, 'I', value, len);
    } else {
        print_hex_line('N', slot, kind == 1 ? 'C' : 'O', value, len);
    }
}

// ---- serial commands --------------------------------------------------------

static uni_hid_device_t* slot_device(const char* tok) {
    if (!tok)
        return NULL;
    uni_hid_device_t* d = uni_hid_device_get_instance_for_idx(atoi(tok));
    if (!d || !uni_hid_parser_switch2_is_device(d)) {
        printf("# no Switch 2 controller in slot %s\n", tok);
        return NULL;
    }
    return d;
}

static unsigned long hexarg(const char* tok) {
    return tok ? strtoul(tok, NULL, 16) : 0;
}

static void cmd_list(void) {
    for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++) {
        uni_hid_device_t* d = uni_hid_device_get_instance_for_idx(i);
        if (!d || !uni_bt_conn_is_connected(&d->conn))
            continue;
        printf("# slot %d: %s pid=%04x ready=%d name='%s'\n", i, type_name(d), d->product_id,
               uni_hid_parser_switch2_is_device(d) ? uni_hid_parser_switch2_is_ready(d) : -1, d->name);
    }
    printf("# every=%lu\n", (unsigned long)g_every);
}

static void run_command(char* line) {
    char* argv[40];
    int argc = 0;
    for (char* t = strtok(line, " \t\r"); t && argc < 40; t = strtok(NULL, " \t\r"))
        argv[argc++] = t;
    if (argc == 0)
        return;
    const char* c = argv[0];

    if (!strcmp(c, "help")) {
        printf("# list | every n | spi slot byte2 addr len | cmd slot cmd byte2 sub [bytes] | "
               "rum slot hf ha lf la | rum slot off | led slot mask | bye slot | keys [del]\n");
    } else if (!strcmp(c, "list")) {
        cmd_list();
    } else if (!strcmp(c, "every") && argc >= 2) {
        g_every = (uint32_t)atoi(argv[1]);
        printf("# every=%lu\n", (unsigned long)g_every);
    } else if (!strcmp(c, "spi") && argc >= 5) {
        uni_hid_device_t* d = slot_device(argv[1]);
        if (!d)
            return;
        uint8_t req[8] = {(uint8_t)hexarg(argv[4]), 0x7e, 0x00, 0x00, 0, 0, 0, 0};
        uint32_t addr = (uint32_t)hexarg(argv[3]);
        req[4] = addr & 0xff;
        req[5] = (addr >> 8) & 0xff;
        req[6] = (addr >> 16) & 0xff;
        req[7] = (addr >> 24) & 0xff;
        uint8_t st = uni_hid_parser_switch2_send_raw_command(d, 0x02, (uint8_t)hexarg(argv[2]), 0x04, req, 8);
        printf("# spi read addr=%06lx len=%02x byte2=%s sent status=%u\n", (unsigned long)addr, req[0], argv[2], st);
    } else if (!strcmp(c, "cmd") && argc >= 5) {
        uni_hid_device_t* d = slot_device(argv[1]);
        if (!d)
            return;
        uint8_t payload[32];
        uint8_t n = 0;
        for (int i = 5; i < argc && n < sizeof(payload); i++)
            payload[n++] = (uint8_t)hexarg(argv[i]);
        uint8_t st = uni_hid_parser_switch2_send_raw_command(d, (uint8_t)hexarg(argv[2]), (uint8_t)hexarg(argv[3]),
                                                             (uint8_t)hexarg(argv[4]), payload, n);
        printf("# cmd sent status=%u\n", st);
    } else if (!strcmp(c, "rum") && argc >= 3) {
        uni_hid_device_t* d = slot_device(argv[1]);
        if (!d)
            return;
        if (!strcmp(argv[2], "off") || argc < 6) {
            uni_hid_parser_switch2_set_raw_rumble(d, NULL);
            printf("# rumble off\n");
            return;
        }
        // Subframe, 40-bit LE: bits 0-9 high freq, 10-19 high amp, 20-29 low freq, 30-39 low amp.
        uint64_t hf = hexarg(argv[2]) & 0x3ff, ha = hexarg(argv[3]) & 0x3ff;
        uint64_t lf = hexarg(argv[4]) & 0x3ff, la = hexarg(argv[5]) & 0x3ff;
        // Safety: cap amplitude at SDL's limit (29000/65535 of full scale = 0x1c4).
        if (ha > 0x1c4)
            ha = 0x1c4;
        if (la > 0x1c4)
            la = 0x1c4;
        uint64_t packed = hf | (ha << 10) | (lf << 20) | (la << 30);
        uint8_t frame[5];
        for (int i = 0; i < 5; i++)
            frame[i] = (uint8_t)(packed >> (8 * i));
        uni_hid_parser_switch2_set_raw_rumble(d, frame);
        printf("# rumble hf=%03llx ha=%03llx lf=%03llx la=%03llx\n", (unsigned long long)hf, (unsigned long long)ha,
               (unsigned long long)lf, (unsigned long long)la);
    } else if (!strcmp(c, "enc") && argc >= 3) {
        // enc <slot> <0|1>: LE Start Encryption with the pairing key (1 = byte-reversed), rand = 0, ediv = 0.
        uni_hid_device_t* d = slot_device(argv[1]);
        if (!d)
            return;
        uint8_t ltk[16], key[16];
        if (!uni_hid_parser_switch2_get_ltk(d, ltk)) {
            printf("# no pairing key yet (pair with SYNC first)\n");
            return;
        }
        bool rev = atoi(argv[2]) != 0;
        for (int i = 0; i < 16; i++)
            key[i] = rev ? ltk[15 - i] : ltk[i];
        uint8_t st = hci_send_cmd(&hci_le_start_encryption, d->conn.handle, 0, 0, 0, key);
        printf("# start encryption (%s key) sent, status %u\n", rev ? "reversed" : "as derived", st);
    } else if (!strcmp(c, "led") && argc >= 3) {
        uni_hid_device_t* d = slot_device(argv[1]);
        if (d)
            uni_hid_parser_switch2_set_player_leds(d, (uint8_t)hexarg(argv[2]));
    } else if (!strcmp(c, "bye") && argc >= 2) {
        uni_hid_device_t* d = slot_device(argv[1]);
        if (d) {
            printf("# disconnecting slot %s\n", argv[1]);
            uni_hid_device_disconnect(d);
        }
    } else if (!strcmp(c, "keys")) {
        if (argc >= 2 && !strcmp(argv[1], "del")) {
            uni_bt_del_keys_unsafe();
            printf("# all stored pairings deleted\n");
        } else {
            uni_bt_list_keys_unsafe();
        }
    } else {
        printf("# unknown command '%s' (try help)\n", c);
    }
}

// Polls USB serial input on the Bluetooth run loop, so commands run on the BT thread.
static void cmd_timer_cb(btstack_timer_source_t* ts) {
    int ch;
    while ((ch = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT) {
        if (ch == '\n' || ch == '\r') {
            if (g_line_len > 0) {
                g_line[g_line_len] = 0;
                run_command(g_line);
                g_line_len = 0;
            }
        } else if (g_line_len < sizeof(g_line) - 1) {
            g_line[g_line_len++] = (char)ch;
        }
    }
    btstack_run_loop_set_timer(ts, 10);
    btstack_run_loop_add_timer(ts);
}

// ---- platform callbacks ---------------------------------------------------

static void my_platform_init(int argc, const char** argv) {
    ARG_UNUSED(argc);
    ARG_UNUSED(argv);
    printf("# joycon2-capture: init\n");
}

static void my_platform_on_init_complete(void) {
    printf("# joycon2-capture: ready, scanning. Hold a Joy-Con's sync button to pair.\n");
    uni_bt_start_scanning_and_autoconnect_unsafe();
    uni_bt_list_keys_unsafe();  // keep pairings (the example deleted them on every boot)
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);

    btstack_run_loop_set_timer_handler(&g_cmd_timer, cmd_timer_cb);
    btstack_run_loop_set_timer(&g_cmd_timer, 10);
    btstack_run_loop_add_timer(&g_cmd_timer);
}

static uni_error_t my_platform_on_device_discovered(bd_addr_t addr, const char* name, uint16_t cod, uint8_t rssi) {
    ARG_UNUSED(addr);
    ARG_UNUSED(cod);
    printf("# discovered '%s' rssi=%d\n", name ? name : "", (int8_t)rssi);
    return UNI_ERROR_SUCCESS;
}

static void my_platform_on_device_connected(uni_hid_device_t* d) {
    printf("# connected slot %d\n", uni_hid_device_get_idx_for_instance(d));
}

static void my_platform_on_device_disconnected(uni_hid_device_t* d) {
    int slot = uni_hid_device_get_idx_for_instance(d);
    printf("# disconnected slot %d\n", slot);
    if (slot >= 0 && slot < CONFIG_BLUEPAD32_MAX_DEVICES)
        g_input_count[slot] = 0;
}

static uni_error_t my_platform_on_device_ready(uni_hid_device_t* d) {
    printf("# ready slot %d: %s pid=%04x\n", uni_hid_device_get_idx_for_instance(d), type_name(d), d->product_id);
    return UNI_ERROR_SUCCESS;
}

static void my_platform_on_controller_data(uni_hid_device_t* d, uni_controller_t* ctl) {
    ARG_UNUSED(d);
    ARG_UNUSED(ctl);
    // Raw reports are printed by the hook; nothing to do here.
}

static const uni_property_t* my_platform_get_property(uni_property_idx_t idx) {
    ARG_UNUSED(idx);
    return NULL;
}

static void my_platform_on_oob_event(uni_platform_oob_event_t event, void* data) {
    ARG_UNUSED(data);
    printf("# oob event 0x%04x\n", event);
}

struct uni_platform* get_my_platform(void) {
    static struct uni_platform plat = {
        .name = "JoyCon2 Capture",
        .init = my_platform_init,
        .on_init_complete = my_platform_on_init_complete,
        .on_device_discovered = my_platform_on_device_discovered,
        .on_device_connected = my_platform_on_device_connected,
        .on_device_disconnected = my_platform_on_device_disconnected,
        .on_device_ready = my_platform_on_device_ready,
        .on_oob_event = my_platform_on_oob_event,
        .on_controller_data = my_platform_on_controller_data,
        .get_property = my_platform_get_property,
    };
    return &plat;
}
