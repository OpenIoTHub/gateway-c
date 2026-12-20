# 单元测试（ctest）。互操作测试见工作区的 tests/interop。

function(oih_add_test name)
    add_executable(${name} ${name}.c ${ARGN})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${OIH_WARNINGS})
    target_link_libraries(${name} PRIVATE oihapp)
    if(OIH_STATIC)
        target_link_options(${name} PRIVATE -static)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 300)
endfunction()

oih_add_test(test_proto)    # msgio / 控制消息 / JWT / base64 / SHA-1 / 地址工具
oih_add_test(test_config)   # 配置文件（YAML 子集）读写
oih_add_test(test_yamux)    # yamux：回显、背压、关闭、协议级帧测试
oih_add_test(test_rs_fec)   # Reed-Solomon 与 FEC（对照 Go 生成的测试向量）
oih_add_test(test_kcp)      # KCP 会话（含丢包）
oih_add_test(test_ws)       # WebSocket 客户端
oih_add_test(test_mdns)     # mDNS 浏览器的报文生成与解析
oih_add_test(test_datagram) # datagram 帧往返与 matter 发现请求
target_include_directories(test_datagram PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
oih_add_test(test_serial_list) # serialList：应答形状、能力参数 list、裁剪
target_include_directories(test_serial_list PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
# ble：库里的网关不带蓝牙（桌面平台没有实现），这里把 oih_ble.c 连同假的平台层单独编一份
oih_add_test(test_ble ${CMAKE_CURRENT_SOURCE_DIR}/../src/core/oih_ble.c)
target_include_directories(test_ble PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
target_compile_definitions(test_ble PRIVATE OIH_ENABLE_BLE=1)
oih_add_test(test_gateway pty_helper.c)  # 网关核心端到端（进程内假服务器）
target_include_directories(test_gateway PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
oih_add_test(test_access_log)  # 访问日志：环形缓冲、target 整理、JSON 转义、/api/access-log

# ESP-IDF 固件里与芯片无关的部分：蓝牙配网的报文逻辑与强制门户（Captive Portal）协议
oih_add_test(test_prov_ble ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/prov_ble_proto.c)
target_include_directories(test_prov_ble PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)
oih_add_test(test_captive_portal ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/captive_portal.c)
target_include_directories(test_captive_portal PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# 发布站点 firmware/index.json：认本芯片的应用镜像，决定要不要提示更新
oih_add_test(test_fw_index ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/fw_index.c)
target_include_directories(test_fw_index PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# 转发缓冲按实测内存取值：纯计算，不依赖 ESP-IDF
oih_add_test(test_fwd_cache ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/fwd_cache.c)
target_include_directories(test_fwd_cache PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 网络恢复与重连策略：纯状态机，不依赖 ESP-IDF
oih_add_test(test_net_recover ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/net_recover.c)
target_include_directories(test_net_recover PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 内置服务 GPIO 安全校验与启动崩溃熔断状态机：纯 C99，不依赖 ESP-IDF
oih_add_test(test_svc_guard ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_guard.c)
target_include_directories(test_svc_guard PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 内置 ESPCAM 服务配置、开发板预设与校验：纯 C99，不依赖 ESP-IDF
oih_add_test(test_espcam_cfg
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_espcam_cfg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_guard.c)
target_include_directories(test_espcam_cfg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 内置迷你 NAS 服务配置、路径穿越防护与 MIME 类型：纯 C99，不依赖 ESP-IDF
oih_add_test(test_nas_cfg
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_nas_cfg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_guard.c)
target_include_directories(test_nas_cfg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 内置 ZigBee / Thread 网关服务配置、芯片预设与冲突校验：纯 C99，不依赖 ESP-IDF
oih_add_test(test_zbthread_cfg
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_zbthread_cfg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_guard.c)
target_include_directories(test_zbthread_cfg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 OTA 新固件自检与自动回滚判定状态机：纯 C99，不依赖 ESP-IDF
oih_add_test(test_ota_verify
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/ota_verify.c)
target_include_directories(test_ota_verify PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

# ESP32 内置 IEEE 802.15.4 Spinel/HDLC-Lite RCP 协议引擎：纯 C99，不依赖 ESP-IDF
oih_add_test(test_zbthread_spinel
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main/svc_zbthread_spinel.c)
target_include_directories(test_zbthread_spinel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../esp-idf/main)

oih_add_test(test_bufpool)

# ---- 可裁剪能力的测试 ----
if(OIH_WITH_MDNS_RESPONDER)
    oih_add_test(test_mdns_responder)    # mDNS 响应器：报文逻辑、畸形查询、真实套接字
endif()
if(OIH_WITH_GRPC)
    oih_add_test(test_hpack)             # HPACK：RFC 7541 附录 C、Go 生成的向量、非法与随机输入
    oih_add_test(test_grpc)              # HTTP/2 + gRPC：端到端、帧级一致性、畸形帧与模糊输入
    # 这两个测试直接使用核心内部的 HPACK / HTTP/2 接口
    target_include_directories(test_hpack PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
    target_include_directories(test_grpc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/core)
    oih_add_test(test_app)               # 命令行程序的 gRPC 部分：GatewayLoginManager、自动申请凭据的纯函数
endif()

# 与真实的 Go 协议栈互通（grpc-go 客户端探测本地 gRPC；grpc-go + TLS 的假管理后端验证自动申请凭据）。
# 需要 Go 工具链，找不到（或无法构建 tests/gotools）时该用例被跳过。全程只用本机回环。
if(OIH_WITH_GRPC AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    add_test(NAME go_interop
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/run_go_interop.sh $<TARGET_FILE:gateway-c>)
    set_tests_properties(go_interop PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
endif()

# 可移植性约束：src/core 与公共头文件不得直接包含系统头文件
add_test(NAME core_portability
    COMMAND ${CMAKE_COMMAND}
        -DCORE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../src/core
        -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../include/oih
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_core_portability.cmake)
