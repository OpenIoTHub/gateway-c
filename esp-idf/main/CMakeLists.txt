# 固件应用层：联网、配网、凭据、管理网页、mDNS 通告、OTA、恢复出厂。
# 协议核心在 components/oih_gateway（gateway-c 的 src/core）。
# bt 始终列在依赖里：MINIMAL_BUILD 只加载被依赖组件的 Kconfig，
# 否则 sdkconfig.defaults.ble 里的 CONFIG_BT_* 会被当成未知符号丢掉。
# BT_ENABLED=n 时这个组件几乎是空的。
idf_component_register(
    SRCS
        "app_main.c"
        "app_config.c"
        "app_gateway.c"
        "net.c"
        "provisioning.c"
        "prov_boot.c"
        "prov_env.c"
        "prov_ble.c"
        "prov_ble_proto.c"
        "web_ui.c"
        "web_i18n.c"
        "mdns_svc.c"
        "factory_reset.c"
        "qemu_diag.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web_i18n.js" "page_index.html" "page_ota.html" "page_portal.html"
    PRIV_REQUIRES
        oih_gateway
        nvs_flash esp_netif esp_event esp_wifi esp_eth esp_timer esp_system
        esp_hw_support esp_http_server lwip wpa_supplicant bt
        app_update esp_app_format esp_driver_gpio
)

# 只有打开外置 PSRAM 的芯片才有 esp_psram 组件。C3 / C6 没有，不能写进固定依赖。
if(CONFIG_SPIRAM)
    idf_component_optional_requires(PRIVATE esp_psram)
endif()

# QEMU 的 open_eth 驱动（main/openeth_mac.c）要用到 ESP-IDF 组件里未公开的寄存器头文件。
# 只在启用该驱动的构建里编译，避免 Wi-Fi 目标去包含这块仅供仿真的代码。
if(CONFIG_ETH_USE_OPENETH)
    idf_component_get_property(eth_dir esp_eth COMPONENT_DIR)
    target_sources(${COMPONENT_LIB} PRIVATE "openeth_mac.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${eth_dir}/src/openeth")
endif()
