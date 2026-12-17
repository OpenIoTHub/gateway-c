/*
 * 内置 ESPCAM 摄像头服务（ESP32 / ESP32-S2 / ESP32-S3）：
 *   - 配置保存在 NVS 键 "svc_espcam"，可由管理网页和 ESP32 网关小程序开关与配置 GPIO 引脚；
 *   - 开启后在独立 HTTP 端口（默认 8081）提供 /capture、/stream、/status、/control；
 *   - 并通过 oih_gateway_register_service 声明为 _iotdevice._tcp（TXT: model=cloud.iothub.devices.espcam），
 *     关闭后立即停止摄像头和 HTTP 服务并注销该 _iotdevice._tcp 服务。
 */
#ifndef OIH_SVC_ESPCAM_H
#define OIH_SVC_ESPCAM_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

/* 本芯片构建是否包含 ESPCAM 驱动支持。 */
bool svc_espcam_supported(void);

/* 开机初始化：加载 NVS 配置，若 enabled=true 则自动启动并登记 _iotdevice._tcp。 */
void svc_espcam_init(void);

/* IP 变化时刷新已登记的 _iotdevice._tcp 记录（未运行时为空操作）。 */
void svc_espcam_refresh_mdns(void);

/* 返回服务状态与配置的 cJSON 对象（调用者 cJSON_Delete）；include_presets 控制是否附带开发板预设表。 */
cJSON *svc_espcam_status_cjson(bool include_presets);

/* 应用并保存新的 JSON 配置。
 * 参数合法且落盘成功时返回 0（即使硬件初始化失败也会把具体错误写进 status 的 error 字段）；
 * 参数不合法、本芯片不支持或写 NVS 失败时返回 -1 并在 err 中写原因。 */
int svc_espcam_configure_json(const char *json, char *err, size_t err_cap);

#endif /* OIH_SVC_ESPCAM_H */
