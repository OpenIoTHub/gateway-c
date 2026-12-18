/*
 * 内置迷你 NAS 服务（TFCard SPI / SDMMC 1-bit & 4-bit / USB Host U盘）：
 *   - 配置保存在 NVS 键 "svc_nas"，可由管理网页和 ESP32 网关小程序开关与配置存储后端/GPIO 引脚；
 *   - 开启后在独立 HTTP 端口（默认 8082）提供文件浏览、下载（支持 Range）、上传、新建目录、重命名、删除与重挂接口；
 *   - 并通过 oih_gateway_register_service 声明为 _iotdevice._tcp（TXT: model=cloud.iothub.services.mini-nas），
 *     关闭后停止 HTTP 服务、卸载存储并注销该 _iotdevice._tcp 服务；
 *   - 具备芯片保留引脚校验、跨服务冲突校验、先试启后落盘及崩溃熔断保护。
 */
#ifndef OIH_SVC_NAS_H
#define OIH_SVC_NAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

/* 本芯片构建是否包含迷你 NAS 服务支持。 */
bool svc_nas_supported(void);

/* 开机初始化：检查熔断保护与配置合法性，若 enabled=true 则受保护地自动启动并登记 _iotdevice._tcp。 */
void svc_nas_init(void);

/* IP 变化时刷新已登记的 _iotdevice._tcp 记录（未运行时为空操作）。 */
void svc_nas_refresh_mdns(void);

/* 查询当前迷你 NAS 若已启用或运行所占用的端口与 GPIO 位图（供其他服务做跨服务冲突检查）。
 * 返回 true 表示已占用，false 表示未开启。 */
bool svc_nas_active_resources(int *port_out, uint64_t *pins_out);

/* 稳定运行达到观察期后，由 svc_guard 回调将当前已启用配置标记为 verified=true。 */
void svc_nas_mark_verified(void);

/* 返回服务状态与配置的 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *svc_nas_status_cjson(bool include_presets);

/* 保存并应用新的 JSON 配置。0 处理完成，-1 参数非法、冲突、不支持或 NVS 失败。 */
int svc_nas_configure_json(const char *json, char *err, size_t err_cap);

#endif /* OIH_SVC_NAS_H */
