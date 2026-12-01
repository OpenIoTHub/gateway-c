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
oih_add_test(test_gateway pty_helper.c)  # 网关核心端到端（进程内假服务器）

# 可移植性约束：src/core 与公共头文件不得直接包含系统头文件
add_test(NAME core_portability
    COMMAND ${CMAKE_COMMAND}
        -DCORE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../src/core
        -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../include/oih
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_core_portability.cmake)
