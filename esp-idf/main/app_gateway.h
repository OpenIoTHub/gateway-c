/*
 * 网关核心（gateway-c 的 src/core）在固件里的宿主：创建核心对象、用 NVS 里的 token 登录、
 * 运行期增删服务器。
 */
#ifndef OIH_APP_GATEWAY_H
#define OIH_APP_GATEWAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_gateway.h"

typedef struct {
    char run_id[64];
    char host[128];
    int tcp_port;
    bool online;
    bool persistent; /* token 保存在 NVS 里（false：来自 Kconfig 的开发用 token） */
} app_server_info_t;

/* 创建核心并登录全部已保存的服务器。0 成功。 */
int app_gateway_start(void);
oih_gateway_t *app_gateway(void);
/* 本机 IPv4 变化后刷新登记给 mDNSFind 的内置网页地址。 */
void app_gateway_refresh_http_service(void);

/* 当前已登录的服务器，返回条数。 */
int app_gateway_servers(app_server_info_t *out, int max);

typedef struct {
    char run_id[64];
    char host[128];
    int tcp_port;
    bool active; /* 选中的那一份：开机和切换时用它登录 */
    bool online;
} app_saved_cfg_t;

/* 已保存的配置（含未登录的）。返回条数。 */
int app_gateway_configs(app_saved_cfg_t *out, int max);
/* 改用已保存的配置登录。当前这份退出登录但 token 仍留在列表里。0 成功。 */
int app_gateway_use(const char *run_id, char *msg, size_t msgcap);

/* 添加一个网关 token：保存到 NVS 并立即登录（同 RunId 的旧会话先被替换）。
 * 0 成功；失败时 msg 给出原因（中文，可直接展示）。 */
int app_gateway_add_token(const char *token, char *msg, size_t msgcap);
/* 删除一个服务器：断开会话并从 NVS 删除 token。0 成功。 */
int app_gateway_remove(const char *run_id);

/* 服务器列表每变化一次加一（mDNS 的 TXT 记录据此刷新）。 */
uint32_t app_gateway_generation(void);

/* 无外置 PSRAM 时的高内存后台任务有序调度（OTA 下载、固件检查、云端申请配置、按需 BLE）：
 *   - 仅在各独立后台工作任务内部调用，内置 HTTP 管理服务（httpd）作为持续运行线程不参与串行调度且永不暂停；
 *   - 串行化高内存任务，避免多个几十 KiB 的瞬时峰值叠加；
 *   - 开工前暂时关闭非关键服务（mDNS 通告）并回收空闲辅助会话；
 *   - min_free_bytes > 0 时检查腾出后的片内空闲内存，不够则立即恢复并返回 false。
 * 有外置 PSRAM 时直接返回 true（不串行、不停服务，保持最大并发性能）。 */
bool app_gateway_heavy_begin(const char *tag, int wait_ms, size_t min_free_bytes);
void app_gateway_heavy_end(const char *tag);

/* 主任务周期性调用：无 PSRAM 且片内空闲低于低水位时自动关闭非关键服务并回收空闲辅助会话，
 * 内存恢复充裕后自动恢复。有 PSRAM 时为空操作。 */
void app_gateway_maintain_low_mem(void);

#endif /* OIH_APP_GATEWAY_H */
