// Joy-Con adapter for the Raspberry Pi Pico 2 W.
// Core 0: Bluetooth (Bluepad32 + BTstack), core 1: USB (TinyUSB), sharing state through shared.c.
#include <btstack_run_loop.h>
#include <pico/cyw43_arch.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <uni.h>

#include "bt_side.h"
#include "log.h"
#include "rumble.h"
#include "sdkconfig.h"
#include "shared.h"
#include "usb_side.h"

int main(void) {
    log_init();
    shared_init();
    rumble_init();
    multicore_launch_core1(usb_core1_main);

    if (cyw43_arch_init()) {
        printf("# failed to initialise the wireless chip\n");
        return -1;
    }
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);  // on until Bluetooth is up

    uni_platform_set_custom(bt_side_platform());
    uni_init(0, NULL);
    btstack_run_loop_execute();  // does not return
    return 0;
}
