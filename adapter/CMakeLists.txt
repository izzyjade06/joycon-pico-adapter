cmake_minimum_required(VERSION 3.13)
# Joy-Con adapter firmware for the Raspberry Pi Pico 2 W.
set(PICO_BOARD pico2_w CACHE STRING "Board")
set(BLUEPAD32_ROOT C:/Modding/bluepad32 CACHE PATH "Bluepad32 checkout (branch joycon-adapter)")
option(ADAPTER_CDC "Add a USB serial port for logs and commands" ON)

set(BTSTACK_ROOT ${PICO_SDK_PATH}/lib/btstack)
include(pico_sdk_import.cmake)
project(joycon_adapter C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
pico_sdk_init()

add_executable(joycon_adapter
    src/main.c src/bt_side.c src/usb_side.c src/usb_descriptors.c src/rumble.c src/log.c src/shared.c)
target_include_directories(joycon_adapter PRIVATE src ${BLUEPAD32_ROOT}/src/components/bluepad32/include)
if(ADAPTER_CDC)
    target_compile_definitions(joycon_adapter PRIVATE ADAPTER_CDC=1)
else()
    target_compile_definitions(joycon_adapter PRIVATE ADAPTER_CDC=0)
endif()

# btstack_config.h / sdkconfig.h / tusb_config.h for every library
include_directories(src)
include_directories(${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/include)
include_directories(${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/include)
include_directories(${BTSTACK_ROOT}/src)
add_compile_definitions(ADAPTER_CDC=$<BOOL:${ADAPTER_CDC}>)

target_link_libraries(joycon_adapter PUBLIC
    pico_stdlib pico_multicore pico_flash
    pico_cyw43_arch_none pico_btstack_classic pico_btstack_cyw43
    tinyusb_device
    bluepad32)

add_subdirectory(${BLUEPAD32_ROOT}/src/components/bluepad32 libbluepad32)

pico_enable_stdio_usb(joycon_adapter 0)   # our own USB device; printf goes to log.c's ring buffer
pico_enable_stdio_uart(joycon_adapter 0)
pico_add_extra_outputs(joycon_adapter)
