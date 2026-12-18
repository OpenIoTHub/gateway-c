/*
 * 内置 ZigBee / Thread 网关服务：
 *   - 兼容主流网络协调器与 RCP 网关设计（SLZB-06 / ZigStar / XZG / OpenThread RCP）：
 *     1. 在具备片内 IEEE 802.15.4 射频的芯片（ESP32-C6 / ESP32-C5）上支持原生 802.15.4 Spinel/HDLC RCP
 *        网络服务（TCP 默认 6638 端口），带 Wi-Fi/802.15.4 射频共存与 2.4 GHz 信道能量扫描；
 *     2. 在所有 ESP32 芯片上支持外接 UART ZigBee/Thread 射频模块（CC2652 / EFR32 / ESP32-H2 等）
 *        TCP↔UART 透传桥接（支持硬件流控 RTS/CTS、RST/BSL 引脚复位与烧录模式触发）；
 *   - 开启后通过 oih_gateway_register_service 登记 _zigbee-coordinator._tcp 与/或 _ot-rcp._tcp，
 *     供 OpenIoTHub（含 org.zigbee.gateway 小程序）、Home Assistant ZHA、Zigbee2MQTT 及 OpenThread Border Router 接入；
 *   - 具备芯片保留引脚校验、跨服务端口/引脚冲突校验、先试启后落盘及崩溃熔断保护。
 */
#ifndef OIH_SVC_ZBTHREAD_H
#define OIH_SVC_ZBTHREAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

/* 本芯片构建是否包含 ZigBee / Thread 网关服务支持。 */
bool svc_zbthread_supported(void);

/* 本芯片构建是否具备片内原生 IEEE 802.15.4 射频支持（ESP32-C6 / ESP32-C5）。 */
bool svc_zbthread_native_154_supported(void);

/* 开机初始化：检查熔断保护与配置合法性，若 enabled=true 则受保护地自动启动并登记服务。 */
void svc_zbthread_init(void);

/* IP 变化时刷新已登记的服务记录（未运行时为空操作）。 */
void svc_zbthread_refresh_mdns(void);

/* 查询当前 ZigBee/Thread 服务若已启用或运行所占用的端口与 GPIO 位图（供其他服务做跨服务冲突检查）。
 * 返回 true 表示已占用，false 表示未开启。 */
bool svc_zbthread_active_resources(int *port_out, uint64_t *pins_out);

/* 稳定运行达到观察期后，由 svc_guard 回调将当前已启用配置标记为 verified=true。 */
void svc_zbthread_mark_verified(void);

/* 返回服务状态与配置的 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *svc_zbthread_status_cjson(bool include_presets);

/* 保存并应用新的 JSON 配置。0 处理完成，-1 参数非法、冲突、不支持或 NVS 失败。 */
int svc_zbthread_configure_json(const char *json, char *err, size_t err_cap);

/* 复位射频模块（原生 802.15.4 复位状态；UART 桥接按需拉低 RST/BSL 引脚）。
 * 0 成功，-1 失败并在 err 中写原因。 */
int svc_zbthread_reset_radio(bool enter_bootloader, char *err, size_t err_cap);

/* 执行 2.4 GHz IEEE 802.15.4 全信道（11~26）能量扫描，返回 cJSON 对象（调用者 cJSON_Delete）。
 * 不支持或扫描失败返回 NULL 并在 err 中写原因。 */
cJSON *svc_zbthread_energy_scan_cjson(char *err, size_t err_cap);

#endif /* OIH_SVC_ZBTHREAD_H */
