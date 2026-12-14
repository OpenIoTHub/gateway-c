# gateway-c 的 ESP32 固件（ESP-IDF 工程）。
#
#   components/oih_gateway   可移植核心（../src/core、../include、../third_party，直接引用不复制）
#                            + ESP-IDF 平台层（../src/platform/esp-idf）
#   main                     固件应用层：联网、配网、凭据、状态网页、mDNS、OTA、恢复出厂
#
# 构建（每个芯片用独立的构建目录与 sdkconfig，见 README.md）：
#   idf.py -B build-esp32c3 -D IDF_TARGET=esp32c3 -D SDKCONFIG=build-esp32c3/sdkconfig build
cmake_minimum_required(VERSION 3.16)

# 发布构建由 build-firmware.sh 传入 OIH_FW_VERSION（提交的 UTC 日期加短提交号，
# 如 20261214-abcdef0）。它写进 esp_app_desc，设备用它和刷机站点上的 version 比较。
# 直接 idf.py build 时不传，版本仍是 oih_config.h 的 OIH_GATEWAY_VERSION。
# esp_app_desc.version 最多 31 个字符。
if(DEFINED OIH_FW_VERSION AND NOT "${OIH_FW_VERSION}" STREQUAL "")
    if(NOT "${OIH_FW_VERSION}" MATCHES "^[0-9A-Za-z._+-]+$")
        message(FATAL_ERROR "OIH_FW_VERSION 含有不能写进版本号的字符：${OIH_FW_VERSION}")
    endif()
    string(LENGTH "${OIH_FW_VERSION}" _oih_fw_ver_len)
    if(_oih_fw_ver_len GREATER 31)
        message(FATAL_ERROR "OIH_FW_VERSION 超过 31 个字符（esp_app_desc.version 的上限）")
    endif()
    set(PROJECT_VER "${OIH_FW_VERSION}")
else()
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../include/oih/oih_config.h" _oih_version_line
         REGEX "^#define OIH_GATEWAY_VERSION ")
    string(REGEX REPLACE ".*\"([^\"]+)\".*" "\\1" PROJECT_VER "${_oih_version_line}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 只构建 main 依赖到的组件（缩短构建时间；不影响固件内容）
idf_build_set_property(MINIMAL_BUILD ON)

project(gateway-c-esp)
