#pragma once
void log_init(void);      // core 0, before anything prints
void log_usb_task(void);  // core 1, in the USB loop
