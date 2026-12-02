# gateway-c 的 ESP32 固件（ESP-IDF 工程）。
#
#   components/oih_gateway   可移植核心（../src/core、../include、../third_party，直接引用不复制）
#                            + ESP-IDF 平台层（../src/platform/esp-idf）
#   main                     固件应用层：联网、配网、凭据、状态网页、mDNS、OTA、恢复出厂
#
# 构建（每个芯片用独立的构建目录与 sdkconfig，见 README.md）：
#   idf.py -B build-esp32c3 -D IDF_TARGET=esp32c3 -D SDKCONFIG=build-esp32c3/sdkconfig build
cmake_minimum_required(VERSION 3.16)

# 固件版本号与核心保持一致（oih_config.h 的 OIH_GATEWAY_VERSION）
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../include/oih/oih_config.h" _oih_version_line
     REGEX "^#define OIH_GATEWAY_VERSION ")
string(REGEX REPLACE ".*\"([^\"]+)\".*" "\\1" PROJECT_VER "${_oih_version_line}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 只构建 main 依赖到的组件（缩短构建时间；不影响固件内容）
idf_build_set_property(MINIMAL_BUILD ON)

project(gateway-c-esp)
