# SPDX-License-Identifier: GPL-3.0-or-later
# kiosk3270 on a Raspberry Pi Pico with a DVI output on GPIO 12-19
# (e.g. Adafruit's PiCowbell HSTX DVI, or a Pico DVI Sock).
#
# Pico 2 W (RP2350): DVI from the HSTX block, 800x600, 100x40 text.
#   export PICO_SDK_PATH=~/pico/pico-sdk
#   cmake -S pico -B pico/build && cmake --build pico/build
#
# Pico W (RP2040): no HSTX, so PicoDVI (github.com/Wren6991/PicoDVI,
# cloned to ~/pico/PicoDVI or -DPICODVI_PATH=...) in text mode.
#   cmake -S pico -B pico/build-w -DPICO_BOARD=pico_w
#   cmake --build pico/build-w
#
# then hold BOOTSEL, plug the Pico in, and copy the .uf2 to it.
cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico2_w CACHE STRING "Board type")
include(pico_sdk_import.cmake)

project(kiosk3270_pico C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(KIOSK_SRC ${CMAKE_CURRENT_LIST_DIR}/../src)
set(FONT ${KIOSK_SRC}/font.c ${KIOSK_SRC}/font_data.c)

if (PICO_PLATFORM STREQUAL "rp2040")
    set(PICODVI_PATH "$ENV{HOME}/pico/PicoDVI" CACHE PATH "PicoDVI clone")
    if (NOT EXISTS ${PICODVI_PATH}/software/libdvi/dvi.c)
        message(FATAL_ERROR "PicoDVI not found at ${PICODVI_PATH}")
    endif()
    add_subdirectory(${PICODVI_PATH}/software/libdvi libdvi)
    set(TERM ${PICODVI_PATH}/software/apps/colour_terminal)

    # The test picture in text mode: 80x32 cells of 3270 font
    add_executable(dvi_test_w dvi_test_w.c dvi_w.c textmode.c
        test_screen.c ${TERM}/tmds_encode_font_2bpp.S ${FONT})
    target_include_directories(dvi_test_w PRIVATE ${KIOSK_SRC} ${TERM}
        ${PICODVI_PATH}/software/include)
    target_compile_definitions(dvi_test_w PRIVATE
        DVI_VERTICAL_REPEAT=1
        DVI_DEFAULT_SERIAL_CONFIG=pico_sock_cfg
        PICO_CORE1_STACK_SIZE=0x200)
    target_compile_options(dvi_test_w PRIVATE -Wall)
    target_link_libraries(dvi_test_w pico_stdlib pico_multicore libdvi)
    pico_enable_stdio_usb(dvi_test_w 1)
    pico_enable_stdio_uart(dvi_test_w 0)
    pico_add_extra_outputs(dvi_test_w)

    # The kiosk: Wi-Fi, TN3270, the host's screen in text mode.  Its
    # settings are in kiosk_config.h (copy kiosk_config.example.h).
    if (EXISTS ${CMAKE_CURRENT_LIST_DIR}/kiosk_config.h)
        add_executable(kiosk3270_w kiosk_w.c dvi_w.c textmode.c
            screen_tn.c ${TERM}/tmds_encode_font_2bpp.S ${FONT}
            ${KIOSK_SRC}/tn3270.c ${KIOSK_SRC}/charset.c)
        target_include_directories(kiosk3270_w PRIVATE
            ${CMAKE_CURRENT_LIST_DIR} ${KIOSK_SRC} ${TERM}
            ${PICODVI_PATH}/software/include)
        target_compile_definitions(kiosk3270_w PRIVATE
            DVI_VERTICAL_REPEAT=1
            DVI_DEFAULT_SERIAL_CONFIG=pico_sock_cfg
            PICO_CORE1_STACK_SIZE=0x200
            TN_MAX_CELLS=4096
            TN_MAX_RECORD=16384
            # the Wi-Fi chip's bus clock, from 252 MHz: the usual speed
            CYW43_PIO_CLOCK_DIV_INT=4
            CYW43_HOST_NAME="kiosk3270")
        target_compile_options(kiosk3270_w PRIVATE -Wall)
        target_link_libraries(kiosk3270_w pico_stdlib pico_multicore
            pico_cyw43_arch_lwip_poll libdvi)
        pico_enable_stdio_usb(kiosk3270_w 1)
        pico_enable_stdio_uart(kiosk3270_w 0)
        pico_add_extra_outputs(kiosk3270_w)
    else()
        message(STATUS "No pico/kiosk_config.h: not building kiosk3270_w "
            "(copy kiosk_config.example.h and fill it in)")
    endif()
else()
    # 800x600 text: 100x40 cells of smooth 8x15 glyphs, each scanline
    # made on core 1 as it's sent (no frame buffer).
    set(HSTX_DEFS KIOSK_HSTX=1 TM_COLS=100 TM_ROWS=40 TM_CW=8 TM_CH=15)
    set(HSTX_LIBS pico_stdlib pico_multicore hardware_dma hardware_irq
        hardware_clocks hardware_vreg)

    # A test picture: frame, colour bars, the 3270 font and a counter,
    # to check the board, the cable and the monitor before anything else.
    add_executable(dvi_test dvi_test.c hstx_dvi.c textmode_hstx.c
        test_screen.c ${FONT})
    target_include_directories(dvi_test PRIVATE ${KIOSK_SRC})
    target_compile_definitions(dvi_test PRIVATE ${HSTX_DEFS})
    target_compile_options(dvi_test PRIVATE -Wall -Wextra)
    target_link_libraries(dvi_test ${HSTX_LIBS})
    pico_enable_stdio_usb(dvi_test 1)
    pico_enable_stdio_uart(dvi_test 0)
    pico_add_extra_outputs(dvi_test)

    # The kiosk, as on the Pico W.  Same kiosk_config.h.
    if (EXISTS ${CMAKE_CURRENT_LIST_DIR}/kiosk_config.h)
        add_executable(kiosk3270_2w kiosk_w.c hstx_dvi.c textmode_hstx.c
            screen_tn.c ${FONT} ${KIOSK_SRC}/tn3270.c ${KIOSK_SRC}/charset.c)
        target_include_directories(kiosk3270_2w PRIVATE
            ${CMAKE_CURRENT_LIST_DIR} ${KIOSK_SRC})
        target_compile_definitions(kiosk3270_2w PRIVATE
            ${HSTX_DEFS}
            TN_MAX_CELLS=4096
            TN_MAX_RECORD=32768
            # the Wi-Fi chip's bus clock, from 200 MHz: 33 MHz
            CYW43_PIO_CLOCK_DIV_INT=3
            CYW43_HOST_NAME="kiosk3270")
        target_compile_options(kiosk3270_2w PRIVATE -Wall)
        target_link_libraries(kiosk3270_2w ${HSTX_LIBS}
            pico_cyw43_arch_lwip_poll)
        pico_enable_stdio_usb(kiosk3270_2w 1)
        pico_enable_stdio_uart(kiosk3270_2w 0)
        pico_add_extra_outputs(kiosk3270_2w)
    else()
        message(STATUS "No pico/kiosk_config.h: not building kiosk3270_2w "
            "(copy kiosk_config.example.h and fill it in)")
    endif()
endif()
