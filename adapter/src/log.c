// printf() goes into a ring buffer (from either core); core 1 drains it to the USB serial port.
// Lines typed into the serial port become console commands for core 0.
#include "log.h"

#include <string.h>

#include "pico/critical_section.h"
#include "pico/stdio/driver.h"
#include "shared.h"
#include "tusb.h"

#define RING 8192
static char ring[RING];
static volatile uint32_t head, tail;  // head: write, tail: read
static critical_section_t ring_cs;

static void out_chars(const char* buf, int len) {
    critical_section_enter_blocking(&ring_cs);
    for (int i = 0; i < len; i++) {
        uint32_t next = (head + 1) % RING;
        if (next == tail)
            break;  // full: drop the rest
        ring[head] = buf[i];
        head = next;
    }
    critical_section_exit(&ring_cs);
}

static stdio_driver_t ring_driver = {
    .out_chars = out_chars,
    .crlf_enabled = true,
};

void log_init(void) {
    critical_section_init(&ring_cs);
    stdio_set_driver_enabled(&ring_driver, true);
}

#if ADAPTER_CDC
static char line[96];
static size_t line_len;
#endif

void log_usb_task(void) {
#if ADAPTER_CDC
    if (!tud_cdc_connected()) {
        return;  // keep buffering until a terminal opens the port
    }
    char chunk[64];
    for (;;) {
        uint32_t avail = tud_cdc_write_available();
        if (avail == 0)
            break;
        int n = 0;
        critical_section_enter_blocking(&ring_cs);
        while (tail != head && n < (int)sizeof(chunk) && (uint32_t)n < avail) {
            chunk[n++] = ring[tail];
            tail = (tail + 1) % RING;
        }
        critical_section_exit(&ring_cs);
        if (n == 0)
            break;
        tud_cdc_write(chunk, (uint32_t)n);
    }
    tud_cdc_write_flush();

    while (tud_cdc_available()) {
        int ch = tud_cdc_read_char();
        if (ch < 0)
            break;
        if (ch == '\r' || ch == '\n') {
            if (line_len) {
                line[line_len] = 0;
                shared_lock();
                if (!g_shared.cmd_pending) {
                    strncpy(g_shared.cmd, line, sizeof(g_shared.cmd) - 1);
                    g_shared.cmd_pending = true;
                }
                shared_unlock();
                line_len = 0;
            }
        } else if (line_len < sizeof(line) - 1) {
            line[line_len++] = (char)ch;
        }
    }
#endif
}
