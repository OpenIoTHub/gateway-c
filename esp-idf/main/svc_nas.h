/*
 * 内置迷你 NAS 服务（TFCard SPI / SDMMC 1-bit & 4-bit / USB Host U盘）：
 *   - 配置保存在 NVS 键 "svc_nas"，可由管理网页和 ESP32 网关小程序开关与配置存储后端/GPIO 引脚；
 *   - 开启后在独立 HTTP 端口（默认 8082）提供文件浏览、下载（支持 Range）、上传、新建目录、重命名、删除与重挂接口；
 *   - 并通过 oih_gateway_register_service 声明为 _iotdevice._tcp（TXT: model=cloud.iothub.services.mini-nas），
 *     关闭后停止 HTTP 服务、卸载存储并注销该 _iotdevice._tcp 服务。
 */
#ifndef OIH_SVC_NAS_H
#define OIH_SVC_NAS_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

/* 本芯片构建是否包含迷你 NAS 服务支持。 */
bool svc_nas_supported(void);

/* 开机初始化：加载 NVS 配置，若 enabled=true 则自动启动并登记 _iotdevice._tcp。 */
void svc_nas_init(void);

/* IP 变化时刷新已登记的 _iotdevice._tcp 记录（未运行时为空操作）。 */
void svc_nas_refresh_mdns(void);

/* 返回服务状态与配置的 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *svc_nas_status_cjson(bool include_presets);

/* 保存并应用新的 JSON 配置。0 保存成功，-1 参数非法、不支持或 NVS 失败。 */
int svc_nas_configure_json(const char *json, char *err, size_t err_cap);

#endif /* OIH_SVC_NAS_H */
