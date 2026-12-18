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
        "fwd_cache.c"
        "net.c"
        "net_recover.c"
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
        "fw_index.c"
        "fw_update.c"
        "svc_guard.c"
        "svc_guard_esp.c"
        "svc_espcam_cfg.c"
        "svc_espcam.c"
        "svc_nas_cfg.c"
        "svc_nas.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web_i18n.js" "page_index.html" "page_ota.html" "page_portal.html"
    PRIV_REQUIRES
        oih_gateway
        nvs_flash esp_netif esp_event esp_wifi esp_eth esp_timer esp_system
        esp_hw_support esp_http_server esp_http_client lwip wpa_supplicant bt
        app_update esp_app_format esp_driver_gpio mbedtls
        fatfs sdmmc esp_driver_sdspi esp_driver_spi
)

# 只有打开外置 PSRAM 的芯片才有 esp_psram 组件。C3 / C6 没有，不能写进固定依赖。
if(CONFIG_SPIRAM)
    idf_component_optional_requires(PRIVATE esp_psram)
endif()

# 内置 ESPCAM 服务（ESP32 / ESP32-S2 / ESP32-S3）。
if(CONFIG_OIH_APP_ESPCAM)
    idf_component_optional_requires(PRIVATE esp32-camera esp_driver_ledc)
endif()

# 内置迷你 NAS 服务的可选硬件驱动（SDMMC / USB Host MSC）。
if(CONFIG_OIH_APP_NAS)
    idf_component_optional_requires(PRIVATE esp_driver_sdmmc)
endif()
if(CONFIG_OIH_APP_NAS_USB_MSC)
    idf_component_optional_requires(PRIVATE usb usb_host_msc)
endif()

# S3 在 esp_psram 里挂上四线/八线自动选择。--wrap 让 IDF 的调用进到 psram_auto_s3.c。
if(CONFIG_IDF_TARGET_ESP32S3 AND CONFIG_SPIRAM)
    if(NOT CONFIG_SPIRAM_MODE_OCT OR NOT CONFIG_SPIRAM_SPEED_40M)
        message(FATAL_ERROR
            "ESP32-S3 要在同一份固件里试四线和八线 PSRAM，必须是八线、40 MHz（sdkconfig.defaults.esp32s3）。"
            "80 MHz 的八线要做时序扫描，扫描在编译时绑死线宽。")
    endif()
    idf_component_get_property(psram_lib esp_psram COMPONENT_LIB)
    idf_component_get_property(psram_dir esp_psram COMPONENT_DIR)
    target_sources(${psram_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/psram_auto_s3.c")
    target_include_directories(${psram_lib} PRIVATE "${psram_dir}/device")
    target_link_options(${psram_lib} INTERFACE
        "LINKER:--wrap=esp_psram_impl_enable"
        "LINKER:--wrap=esp_psram_impl_get_physical_size"
        "LINKER:--wrap=esp_psram_impl_get_available_size"
        "LINKER:--wrap=esp_psram_impl_get_cs_io")
endif()

# C3 / C2 的临界区补丁（main/intc_fence.c，espressif/esp-idf#19337）。放进 freertos 组件的库里，
# -u 让链接器一定把它拉进来。
if(CONFIG_IDF_TARGET_ESP32C3 OR CONFIG_IDF_TARGET_ESP32C2)
    idf_component_get_property(freertos_lib freertos COMPONENT_LIB)
    target_sources(${freertos_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/intc_fence.c")
    target_link_options(${freertos_lib} INTERFACE
        "LINKER:--wrap=vPortEnterCritical"
        "LINKER:--wrap=xPortSetInterruptMaskFromISR"
        "LINKER:-u,__wrap_vPortEnterCritical"
        "LINKER:-u,__wrap_xPortSetInterruptMaskFromISR")
endif()

# QEMU 的 open_eth 驱动（main/openeth_mac.c）要用到 ESP-IDF 组件里未公开的寄存器头文件。
# 只在启用该驱动的构建里编译，避免 Wi-Fi 目标去包含这块仅供仿真的代码。
if(CONFIG_ETH_USE_OPENETH)
    idf_component_get_property(eth_dir esp_eth COMPONENT_DIR)
    target_sources(${COMPONENT_LIB} PRIVATE "openeth_mac.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${eth_dir}/src/openeth")
endif()
