# Waveshare ESP32-C6-Touch-AMOLED-2.06 sub receiver (branch receiver/esp32 only):
# STA + UDP, MIN_MODEM + auto light-sleep, 410x502 AMOLED, touch, BOOT button.
# Build from the repository root:
#   idf.py -C firmware/receiver_amoled -B firmware/receiver_amoled/build build
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common")
if(NOT DEFINED SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hearing_alert_amoled)
