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
set(OIH_WITH_SSH "AUTO" CACHE STRING "SSH 支持（ConnectSSH，libssh2 后端）：AUTO | ON | OFF")
set_property(CACHE OIH_WITH_SSH PROPERTY STRINGS AUTO ON OFF)
option(OIH_WITH_MDNS_RESPONDER "mDNS 通告（_openiothub-gateway._tcp 响应器）" ON)
option(OIH_WITH_GRPC "HTTP/2 + 一元 gRPC：本地 GatewayLoginManager、首次运行自动申请凭据（后者还需要 TLS）" ON)
option(OIH_WITH_DESKTOP "扩展能力 desktop：GetGatewayInfo 里报告本机正在监听的远程桌面端口（3389 / 5900）" ON)
set(OIH_ACCESS_LOG_CAPACITY "" CACHE STRING "访问日志最多保留的条数（留空取 oih_config.h 的缺省 200；0 = 不编入）")
option(OIH_BUILD_TESTS "构建单元测试" ON)
option(OIH_STATIC "静态链接可执行文件（musl 等）" OFF)
set(OIH_BUILD_VERSION "" CACHE STRING "覆盖 OIH_GATEWAY_VERSION")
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
    src/core/oih_access_log.c
    src/core/oih_datagram.c
    src/core/oih_matter.c
    src/core/oih_ble.c        # 扩展能力 ble：只在平台实现了蓝牙接口（OIH_ENABLE_BLE）时有内容，桌面平台编译为空
    src/core/oih_ws.c
    src/core/oih_mdns.c
    src/core/oih_rs.c
    src/core/oih_fec.c
    src/core/oih_kcp.c
    src/core/oih_p2p.c
)

# ---- 可裁剪的核心扩展 ----
# 每项能力自成文件，核心的其他文件不引用它们的符号：受限目标（ESP-IDF 等）不需要时不编译对应文件即可。
# IPv6 直连监听（默认不开启，由应用调用 oih_gateway_start_ipv6_listener）
list(APPEND OIH_CORE_SOURCES src/core/oih_ipv6.c)
# 特性宏（OIH_ENABLE_*）：未定义时对应的源文件编译为空，核心不引用相关的平台接口
set(OIH_FEATURE_DEFINITIONS "")
if(NOT OIH_BUILD_VERSION STREQUAL "")
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_GATEWAY_VERSION="${OIH_BUILD_VERSION}")
endif()
# 访问日志的容量：网关对象里的定长数组，编译期决定
if(NOT OIH_ACCESS_LOG_CAPACITY STREQUAL "")
    if(NOT OIH_ACCESS_LOG_CAPACITY MATCHES "^[0-9]+$")
        message(FATAL_ERROR "OIH_ACCESS_LOG_CAPACITY 必须是非负整数")
    endif()
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ACCESS_LOG_CAPACITY=${OIH_ACCESS_LOG_CAPACITY})
endif()
# 远程桌面端口探测只用到 PAL 的 TCP 连接，没有单独的源文件
if(OIH_WITH_DESKTOP)
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ENABLE_DESKTOP=1)
endif()
# mDNS 响应器：需要平台实现 oih_pal.h"网络接口"一节（netif_*.c）
if(OIH_WITH_MDNS_RESPONDER)
    list(APPEND OIH_CORE_SOURCES src/core/oih_mdns_responder.c)
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ENABLE_MDNS_RESPONDER=1)
endif()
# HTTP/2（h2c 服务端 + 客户端）、HPACK、一元 gRPC 与 protobuf 小工具：只依赖 PAL 的套接字与线程
if(OIH_WITH_GRPC)
    list(APPEND OIH_CORE_SOURCES
        src/core/oih_hpack.c
        src/core/oih_h2.c
        src/core/oih_grpc.c
    )
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ENABLE_GRPC=1)
endif()

# ---- 平台抽象层 ----
if(WIN32)
    set(OIH_PLATFORM_SOURCES
        src/platform/win32/pal_win32.c
        src/platform/win32/sysinfo_win32.c
        src/platform/win32/serial_win32.c
        src/platform/win32/netif_win32.c
    )
    set(OIH_PLATFORM_LIBS ws2_32 iphlpapi advapi32 setupapi)
else()
    set(OIH_PLATFORM_SOURCES
        src/platform/posix/pal_posix.c
        src/platform/posix/sysinfo_posix.c
        src/platform/posix/serial_posix.c
        src/platform/posix/netif_posix.c
    )
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
    set(OIH_PLATFORM_LIBS Threads::Threads)

    # 32 位目标（MIPS / ARMv5 / PowerPC / ARC 等）上 64 位或 32 位 __atomic_* 可能需要 libatomic
    include(CheckCSourceCompiles)
    set(OIH_ATOMIC_TEST_SRC "
#include <stdint.h>
int main(void) {
    uint64_t a = 0;
    int i = 0;
    void *p = 0, *e = 0;
    __atomic_store_n(&a, 1u, __ATOMIC_RELAXED);
    (void)__atomic_load_n(&a, __ATOMIC_RELAXED);
    (void)__atomic_add_fetch(&i, 1, __ATOMIC_RELAXED);
    (void)__atomic_exchange_n(&i, 2, __ATOMIC_ACQ_REL);
    (void)__atomic_compare_exchange_n(&p, &e, (void *)1, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);
    return (int)a + i;
}
")
    check_c_source_compiles("${OIH_ATOMIC_TEST_SRC}" OIH_HAS_BUILTIN_ATOMICS)
    if(NOT OIH_HAS_BUILTIN_ATOMICS)
        set(CMAKE_REQUIRED_LIBRARIES atomic)
        check_c_source_compiles("${OIH_ATOMIC_TEST_SRC}" OIH_HAS_LIBATOMIC)
        unset(CMAKE_REQUIRED_LIBRARIES)
        if(OIH_HAS_LIBATOMIC)
            list(APPEND OIH_PLATFORM_LIBS atomic)
        endif()
    endif()
endif()
list(APPEND OIH_PLATFORM_SOURCES src/platform/bufpool.c)

# ---- 可裁剪能力的平台部分 ----
# 网络接口枚举（netif_*.c）datagram 的链路本地发送和 mDNS 响应器都要用，始终编入。
# tap / tun 子服务：目前只有 Linux / Android（/dev/net/tun）的实现；其他平台不提供这两项能力
if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$")
    list(APPEND OIH_PLATFORM_SOURCES src/platform/posix/tuntap_posix.c)
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ENABLE_TUNTAP=1)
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

# ---- SSH（可选特性，ConnectSSH）----
# 与 TLS 相同的约定：AUTO 在本机编译时找到 libssh2 就启用，交叉编译时不查找；
# ON 必须找到（交叉编译时由调用者提供目标平台的 libssh2）；OFF 强制关闭。
set(OIH_SSH_BACKEND "none")
if(NOT OIH_WITH_SSH STREQUAL "OFF")
    if(OIH_WITH_SSH STREQUAL "ON" OR NOT CMAKE_CROSSCOMPILING)
        # 优先用 pkg-config（静态链接时能带出 libssh2 自身的依赖），否则直接找头文件与库
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(OIH_LIBSSH2 QUIET IMPORTED_TARGET libssh2)
        endif()
        if(OIH_LIBSSH2_FOUND)
            set(OIH_SSH_LIBS PkgConfig::OIH_LIBSSH2)
            set(OIH_SSH_BACKEND "libssh2")
        else()
            find_path(OIH_LIBSSH2_INCLUDE_DIR libssh2.h)
            find_library(OIH_LIBSSH2_LIBRARY NAMES ssh2 libssh2)
            if(OIH_LIBSSH2_INCLUDE_DIR AND OIH_LIBSSH2_LIBRARY)
                set(OIH_SSH_LIBS ${OIH_LIBSSH2_LIBRARY})
                set(OIH_SSH_INCLUDE_DIRS ${OIH_LIBSSH2_INCLUDE_DIR})
                set(OIH_SSH_BACKEND "libssh2")
            endif()
        endif()
    endif()
    if(OIH_WITH_SSH STREQUAL "ON" AND OIH_SSH_BACKEND STREQUAL "none")
        message(FATAL_ERROR "OIH_WITH_SSH=ON 但找不到 libssh2（pkg-config libssh2，或 libssh2.h 与 libssh2 库）")
    endif()
endif()
if(OIH_SSH_BACKEND STREQUAL "libssh2")
    list(APPEND OIH_PLATFORM_SOURCES src/platform/ssh/ssh_libssh2.c)
    list(APPEND OIH_PLATFORM_LIBS ${OIH_SSH_LIBS})
    list(APPEND OIH_FEATURE_DEFINITIONS OIH_ENABLE_SSH=1)
endif()
message(STATUS "gateway-c: SSH backend = ${OIH_SSH_BACKEND}")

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
if(OIH_SSH_INCLUDE_DIRS)
    target_include_directories(oihgateway PRIVATE ${OIH_SSH_INCLUDE_DIRS})
endif()
target_compile_definitions(oihgateway PUBLIC CJSON_NESTING_LIMIT=64 ${OIH_FEATURE_DEFINITIONS})
target_compile_options(oihgateway PRIVATE ${OIH_WARNINGS})
target_link_libraries(oihgateway PUBLIC ${OIH_PLATFORM_LIBS})

# ---- 命令行程序 ----
set(OIH_APP_SOURCES
    src/app/config.c
    src/app/qr.c
    src/app/http_server.c
    src/app/advertise.c
    src/app/login_service.c
    src/app/autosetup.c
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
