# gateway-c 的可移植核心 + ESP-IDF 平台层，作为一个 ESP-IDF component。
#
# 源文件直接引用仓库里的 src/core、src/platform/esp-idf 与 third_party，不做复制。
# 核心源文件逐个列出（而不是 GLOB）：核心新增模块时由这里决定是否纳入固件。
get_filename_component(GWC_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(GWC_CORE "${GWC_ROOT}/src/core")
set(GWC_PLAT "${GWC_ROOT}/src/platform/esp-idf")
set(GWC_TP   "${GWC_ROOT}/third_party")

# ---- 必选：消息层、yamux、会话与流分发、TCP/UDP 转发、子服务 ----
set(srcs
    "${GWC_CORE}/oih_log.c"
    "${GWC_CORE}/oih_util.c"
    "${GWC_CORE}/oih_stream.c"
    "${GWC_CORE}/oih_msg.c"
    "${GWC_CORE}/oih_yamux.c"
    "${GWC_CORE}/oih_gateway.c"
    "${GWC_CORE}/oih_handler.c"
    "${GWC_CORE}/oih_services.c"
    "${GWC_CORE}/oih_access_log.c"
    "${GWC_CORE}/oih_datagram.c"
    "${GWC_PLAT}/pal_esp.c"
    "${GWC_ROOT}/src/platform/bufpool.c"
    "${GWC_PLAT}/sysinfo_esp.c"
    "${GWC_PLAT}/serial_esp.c"
    "${GWC_PLAT}/store_core.c"
    "${GWC_PLAT}/store_nvs.c"
    "${GWC_PLAT}/feature_stubs.c"
    "${GWC_PLAT}/netif_esp.c"
    "${GWC_TP}/cjson/cJSON.c"
    "${GWC_TP}/qrcodegen/qrcodegen.c"
)
set(third_party_srcs
    "${GWC_TP}/cjson/cJSON.c"
    "${GWC_TP}/qrcodegen/qrcodegen.c"
)

# ---- 可裁剪（Kconfig：Component config → OpenIoTHub gateway）----
# 关闭的模块由 feature_stubs.c 提供"不支持"的替身。
if(CONFIG_OIH_WS)
    list(APPEND srcs "${GWC_CORE}/oih_ws.c")
endif()
if(CONFIG_OIH_P2P)
    list(APPEND srcs
        "${GWC_CORE}/oih_rs.c"
        "${GWC_CORE}/oih_fec.c"
        "${GWC_CORE}/oih_kcp.c"
        "${GWC_CORE}/oih_p2p.c"
        "${GWC_TP}/ikcp/ikcp.c")
    list(APPEND third_party_srcs "${GWC_TP}/ikcp/ikcp.c")
endif()
if(CONFIG_OIH_MDNS_FIND OR CONFIG_OIH_MDNS_RESPONDER)
    list(APPEND srcs
        "${GWC_CORE}/oih_mdns.c"
        "${GWC_CORE}/oih_matter.c")
endif()
if(CONFIG_OIH_MDNS_RESPONDER)
    list(APPEND srcs "${GWC_CORE}/oih_mdns_responder.c")
endif()
# 扩展能力 ble：核心的 oih_ble.c + NimBLE 实现的平台层
if(CONFIG_OIH_BLE)
    list(APPEND srcs
        "${GWC_CORE}/oih_ble.c"
        "${GWC_PLAT}/ble_nimble.c")
endif()
if(CONFIG_OIH_TLS)
    list(APPEND srcs "${GWC_PLAT}/tls_mbedtls.c")
else()
    list(APPEND srcs "${GWC_ROOT}/src/platform/tls/tls_none.c")
endif()
# 管理页“从服务器获取配置”：一元 gRPC 客户端（HTTP/2 + HPACK）与桌面版同一份 autosetup.c。
if(CONFIG_OIH_APP_CLOUD_LOGIN)
    list(APPEND srcs
        "${GWC_CORE}/oih_h2.c"
        "${GWC_CORE}/oih_hpack.c"
        "${GWC_CORE}/oih_grpc.c"
        "${GWC_ROOT}/src/app/autosetup.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS
        "${GWC_ROOT}/include"
        "${GWC_TP}/cjson"
        "${GWC_TP}/qrcodegen"
        "${GWC_PLAT}"
    PRIV_INCLUDE_DIRS
        "${GWC_CORE}"
        "${GWC_TP}/ikcp"
        "${GWC_ROOT}/src/app"
    # bt 始终列上（与 main 相同）：BT_ENABLED=n 时它几乎是空的，打开 OIH_BLE 时要它的 NimBLE 头文件
    PRIV_REQUIRES
        lwip esp_netif esp_timer esp_hw_support esp_system heap
        mbedtls nvs_flash app_update bootloader_support esp_partition
        esp_driver_uart soc bt
)

# 第三方代码保持原样，不套用工程的告警级别
set_source_files_properties(${third_party_srcs} PROPERTIES COMPILE_OPTIONS "-w")

# 固件整体用 -Os 保 Flash 余量；数据转发热路径单独用 -O2，换来内联与循环优化而只增加几 KiB Flash
set(hot_srcs
    "${GWC_CORE}/oih_yamux.c"
    "${GWC_CORE}/oih_stream.c"
    "${GWC_ROOT}/src/platform/bufpool.c"
    "${GWC_PLAT}/pal_esp.c"
)
if(CONFIG_OIH_P2P)
    list(APPEND hot_srcs
        "${GWC_CORE}/oih_kcp.c"
        "${GWC_CORE}/oih_rs.c"
        "${GWC_CORE}/oih_fec.c")
endif()
set_source_files_properties(${hot_srcs} PROPERTIES COMPILE_OPTIONS "-O2")

if(CONFIG_OIH_APP_CLOUD_LOGIN)
    # 桌面版的缺省缓冲对 ESP32 太大。只做一次申请凭据的客户端调用。
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        OIH_ENABLE_GRPC=1
        OIH_GRPC_MAX_MESSAGE=4096
        OIH_GRPC_MAX_CONNS=2
        OIH_H2_MAX_STREAMS=2
        OIH_H2_HEADER_TABLE_SIZE=512
        OIH_H2_MAX_HEADER_BLOCK=2048)
    target_include_directories(${COMPONENT_LIB} PUBLIC "${GWC_ROOT}/src/app")
endif()

# 发布版本覆盖 oih_config.h 里的缺省值（该头用 #ifndef，命令行 -D 优先）。
# 与工程 CMakeLists 里的 PROJECT_VER 是同一串，登录上报、管理页和 esp_app_desc 才对得上。
if(DEFINED OIH_FW_VERSION AND NOT "${OIH_FW_VERSION}" STREQUAL "")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC "OIH_GATEWAY_VERSION=\"${OIH_FW_VERSION}\"")
endif()

# ---- 编译期配置：Kconfig → oih_config.h 的宏 ----
# PUBLIC：固件应用层看到的缺省值与核心一致。
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    # 控制消息都是扁平对象：收紧 JSON 嵌套深度；不使用 cJSON 的全局错误指针（非线程安全）
    CJSON_NESTING_LIMIT=64
    CJSON_NO_GLOBAL_ERROR
    OIH_MSG_MAX_FRAME=${CONFIG_OIH_MSG_MAX_FRAME}
    OIH_YAMUX_MAX_STREAMS=${CONFIG_OIH_YAMUX_MAX_STREAMS}
    OIH_YAMUX_ACCEPT_BACKLOG=${CONFIG_OIH_YAMUX_ACCEPT_BACKLOG}
    OIH_YAMUX_STREAM_BUF_INIT=${CONFIG_OIH_YAMUX_STREAM_BUF_INIT}
    OIH_YAMUX_STREAM_BUF_MAX=${CONFIG_OIH_YAMUX_STREAM_BUF_MAX}
    OIH_YAMUX_MAX_FRAME_PAYLOAD=${CONFIG_OIH_YAMUX_MAX_FRAME_PAYLOAD}
    OIH_YAMUX_READ_BUF=${CONFIG_OIH_YAMUX_READ_BUF}
    OIH_DIAL_TIMEOUT_MS=${CONFIG_OIH_DIAL_TIMEOUT_MS}
    OIH_PUMP_BUF=${CONFIG_OIH_PUMP_BUF}
    OIH_UDP_MAX_DATAGRAM=${CONFIG_OIH_UDP_MAX_DATAGRAM}
    OIH_MAX_SUBSESSION_DEPTH=${CONFIG_OIH_MAX_SUBSESSION_DEPTH}
    OIH_SCAN_WORKERS=${CONFIG_OIH_SCAN_WORKERS}
    OIH_SCAN_TIMEOUT_MS=${CONFIG_OIH_SCAN_TIMEOUT_MS}
    OIH_MDNS_MAX_RESULTS=${CONFIG_OIH_MDNS_MAX_RESULTS}
    # Wi-Fi MTU 1500，嵌入式只需 1-2 个接口表项与紧凑 mDNS 收包缓冲，省下约 10 KiB 常驻 + 7 KiB 浏览峰值片内堆
    OIH_MDNS_MAX_PKT=2048
    OIH_MDNS_RESPONDER_RX_BUF=1536
    OIH_MDNS_MAX_IFADDRS=8
    OIH_MDNS_MAX_IFS=4
    OIH_MDNS_MAX_ADDRS=4
    OIH_MDNS_MAX_TXT=24
    OIH_KCP_SND_WND=${CONFIG_OIH_KCP_SND_WND}
    OIH_KCP_RCV_WND=${CONFIG_OIH_KCP_RCV_WND}
    OIH_STORE_MAX_TOKENS=${CONFIG_OIH_MAX_SERVERS}
    # 访问日志（PROTOCOL §12.1）：网关对象里的定长数组；容量为 0 时不编入
    OIH_ACCESS_LOG_CAPACITY=${CONFIG_OIH_ACCESS_LOG_CAPACITY}
    OIH_ACCESS_LOG_TARGET_MAX=${CONFIG_OIH_ACCESS_LOG_TARGET_MAX}
    OIH_ACCESS_LOG_ERROR_MAX=${CONFIG_OIH_ACCESS_LOG_ERROR_MAX}
)
if(CONFIG_OIH_FEC_RECOVER)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_FEC_RECOVER=1)
else()
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_FEC_RECOVER=0)
endif()
if(CONFIG_OIH_MDNS_RESPONDER)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_ENABLE_MDNS_RESPONDER=1)
endif()
if(CONFIG_OIH_BLE)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        OIH_ENABLE_BLE=1
        OIH_BLE_ADV_QUEUE_MAX=${CONFIG_OIH_BLE_ADV_QUEUE_MAX}
        OIH_BLE_QUEUE_MAX=${CONFIG_OIH_BLE_QUEUE_MAX}
        OIH_BLE_ADV_CACHE=${CONFIG_OIH_BLE_ADV_CACHE})
endif()
# 被 Kconfig 裁掉、由替身顶替的能力：告诉核心不要把它们列进 GetGatewayInfo 的能力清单（PROTOCOL §6.1），
# 对应的请求按"不认识"处理。固件不定义 OIH_ENABLE_SSH / OIH_ENABLE_TUNTAP / OIH_ENABLE_DESKTOP，
# 所以 ssh、tap、tun、desktop 始终不提供；files 核心没有实现。
if(NOT CONFIG_OIH_WS)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_DISABLE_WS=1)
endif()
if(NOT CONFIG_OIH_P2P)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_DISABLE_P2P=1)
endif()
if(NOT CONFIG_OIH_MDNS_FIND AND NOT CONFIG_OIH_MDNS_RESPONDER)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_DISABLE_MDNS=1 OIH_DISABLE_MATTER=1)
endif()
if(NOT CONFIG_OIH_SERIAL)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC OIH_DISABLE_SERIAL=1)
endif()
