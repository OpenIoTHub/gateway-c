# gateway-c：OpenIoTHub 网关的 C 实现（可移植核心 + 平台抽象层 + 命令行程序）
cmake_minimum_required(VERSION 3.16)
project(gateway-c VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# ---- 选项 ----
set(OIH_WITH_TLS "AUTO" CACHE STRING "TLS 支持（ConnectSTCP / ConnectWss / CheckStatus tls）：AUTO | ON | OFF")
set_property(CACHE OIH_WITH_TLS PROPERTY STRINGS AUTO ON OFF)
option(OIH_BUILD_TESTS "构建单元测试" ON)
option(OIH_STATIC "静态链接可执行文件（musl 等）" OFF)
set(OIH_BUILD_COMMIT "" CACHE STRING "写入 --version 输出的提交号")
set(OIH_BUILD_BY "" CACHE STRING "写入 --version 输出的构建者")

set(OIH_WARNINGS -Wall -Wextra)

# ---- 第三方（保持原样，不套用本工程的告警级别）----
add_library(oih_third_party OBJECT
    third_party/cjson/cJSON.c
    third_party/qrcodegen/qrcodegen.c
    third_party/ikcp/ikcp.c
)
target_include_directories(oih_third_party PUBLIC
    third_party/cjson
    third_party/qrcodegen
    third_party/ikcp
)
# 控制消息都是扁平对象：收紧 JSON 嵌套深度，避免恶意输入耗尽线程栈
target_compile_definitions(oih_third_party PUBLIC CJSON_NESTING_LIMIT=64 CJSON_NO_GLOBAL_ERROR)
target_compile_options(oih_third_party PRIVATE -w)

# ---- 可移植核心：只依赖 C99 标准库 + include/oih 的 PAL 接口 ----
set(OIH_CORE_SOURCES
    src/core/oih_log.c
    src/core/oih_util.c
    src/core/oih_stream.c
    src/core/oih_msg.c
    src/core/oih_yamux.c
    src/core/oih_gateway.c
    src/core/oih_handler.c
    src/core/oih_services.c
    src/core/oih_ws.c
    src/core/oih_mdns.c
    src/core/oih_rs.c
    src/core/oih_fec.c
    src/core/oih_kcp.c
    src/core/oih_p2p.c
)

# ---- 平台抽象层 ----
if(WIN32)
    set(OIH_PLATFORM_SOURCES
        src/platform/win32/pal_win32.c
        src/platform/win32/sysinfo_win32.c
    )
    set(OIH_PLATFORM_LIBS ws2_32 iphlpapi advapi32)
else()
    set(OIH_PLATFORM_SOURCES
        src/platform/posix/pal_posix.c
        src/platform/posix/sysinfo_posix.c
        src/platform/posix/serial_posix.c
    )
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
    set(OIH_PLATFORM_LIBS Threads::Threads)
endif()

# ---- TLS（可选特性）----
set(OIH_TLS_BACKEND "none")
if(NOT OIH_WITH_TLS STREQUAL "OFF")
    if(OIH_WITH_TLS STREQUAL "ON")
        find_package(OpenSSL REQUIRED)
    elseif(NOT CMAKE_CROSSCOMPILING)
        find_package(OpenSSL QUIET)
    endif()
    if(OpenSSL_FOUND)
        set(OIH_TLS_BACKEND "openssl")
    endif()
endif()
if(OIH_TLS_BACKEND STREQUAL "openssl")
    list(APPEND OIH_PLATFORM_SOURCES src/platform/tls/tls_openssl.c)
    list(APPEND OIH_PLATFORM_LIBS OpenSSL::SSL OpenSSL::Crypto)
else()
    list(APPEND OIH_PLATFORM_SOURCES src/platform/tls/tls_none.c)
endif()
message(STATUS "gateway-c: TLS backend = ${OIH_TLS_BACKEND}")

add_library(oihgateway STATIC
    ${OIH_CORE_SOURCES}
    ${OIH_PLATFORM_SOURCES}
    $<TARGET_OBJECTS:oih_third_party>
)
target_include_directories(oihgateway PUBLIC
    include
    third_party/cjson
    third_party/qrcodegen
    third_party/ikcp
)
target_compile_definitions(oihgateway PUBLIC CJSON_NESTING_LIMIT=64)
target_compile_options(oihgateway PRIVATE ${OIH_WARNINGS})
target_link_libraries(oihgateway PUBLIC ${OIH_PLATFORM_LIBS})

# ---- 命令行程序 ----
set(OIH_APP_SOURCES
    src/app/config.c
    src/app/qr.c
    src/app/http_server.c
)
add_library(oihapp STATIC ${OIH_APP_SOURCES})
target_include_directories(oihapp PUBLIC src/app)
target_compile_options(oihapp PRIVATE ${OIH_WARNINGS})
target_link_libraries(oihapp PUBLIC oihgateway)

string(TIMESTAMP OIH_BUILD_DATE "%Y-%m-%dT%H:%M:%SZ" UTC)
add_executable(gateway-c src/app/main.c)
target_compile_options(gateway-c PRIVATE ${OIH_WARNINGS})
target_compile_definitions(gateway-c PRIVATE
    OIH_BUILD_COMMIT="${OIH_BUILD_COMMIT}"
    OIH_BUILD_DATE="${OIH_BUILD_DATE}"
    OIH_BUILD_BY="${OIH_BUILD_BY}"
)
target_link_libraries(gateway-c PRIVATE oihapp)
if(OIH_STATIC)
    target_link_options(gateway-c PRIVATE -static)
endif()
# 与工作区 Makefile 的约定一致：可执行文件直接位于构建目录根部
set_target_properties(gateway-c PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

install(TARGETS gateway-c RUNTIME DESTINATION bin)

# ---- 单元测试 ----
if(OIH_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
