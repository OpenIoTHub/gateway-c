/*
 * OTA 新固件启动自检与回滚判定（纯 C99，无 ESP-IDF 依赖，便于宿主单元测试）。
 *
 * 配合 ESP-IDF 的 CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 使用：
 *   1. OTA 写入新分区并重启后，bootloader 会把新分区状态置为 ESP_OTA_IMG_PENDING_VERIFY；
 *   2. 在调用 esp_ota_mark_app_valid_cancel_rollback() 之前，若新固件发生崩溃、panic、
 *      看门狗超时、断电或主动判定自检失败并调用 esp_ota_mark_app_invalid_rollback_and_reboot()，
 *      bootloader 会自动切回旧固件分区运行；
 *   3. 本模块在主循环里持续评估联网、网关核心、内置网页、线程创建与片内内存健康度，
 *      稳定通过观察期后再允许确认新固件有效，避免一启动就误确认带延迟崩溃/OOM 缺陷的新固件。
 */
#ifndef OIH_APP_OTA_VERIFY_H
#define OIH_APP_OTA_VERIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 至少稳定运行这么久（且联网/核心/网页/内存健康）才确认新固件有效 */
#define OIH_OTA_VERIFY_MIN_MS        15000u
/* 配置了服务器但云端暂不可达时，本地核心连续稳定满这么久仍确认有效（避免外网临时故障误回滚） */
#define OIH_OTA_VERIFY_MAX_MS        30000u
/* 自检期间网络持续断开超过这么久判定异常并回滚 */
#define OIH_OTA_VERIFY_NET_DOWN_MS   20000u
/* 自检期间片内可用内存持续低于严重阈值超过这么久判定异常并回滚 */
#define OIH_OTA_VERIFY_LOW_MEM_MS    6000u
/* 片内内存严重告警阈值与确认健康阈值 */
#define OIH_OTA_VERIFY_CRIT_MEM_BYTES 8192u
#define OIH_OTA_VERIFY_OK_MEM_BYTES   12288u

typedef enum {
    OIH_OTA_VERDICT_WAIT = 0,     /* 继续观察 */
    OIH_OTA_VERDICT_CONFIRM = 1,  /* 自检通过，可以确认有效并取消回滚 */
    OIH_OTA_VERDICT_ROLLBACK = 2, /* 检测到严重异常，应立即回滚到旧固件 */
} oih_ota_verdict_t;

typedef struct {
    uint64_t now_ms;
    bool net_up;              /* 本机已取得 IP（Wi-Fi / 以太网正常） */
    bool gateway_running;     /* 网关核心已启动 */
    bool web_ui_running;      /* 内置管理网页已启动 */
    bool has_servers;         /* 是否已配置服务器 token */
    bool any_server_online;   /* 是否至少有一个服务器已登录在线 */
    uint32_t thread_failures; /* 网关线程创建失败累计次数 */
    size_t internal_free;     /* 当前片内可用堆字节数 */
    size_t min_internal_free; /* 确认所需片内健康底线；0 表示取 OIH_OTA_VERIFY_OK_MEM_BYTES */
} oih_ota_health_t;

typedef struct {
    bool pending;               /* 本次启动是否处于待验证（ESP_OTA_IMG_PENDING_VERIFY） */
    bool confirmed;             /* 已确认有效 */
    uint64_t start_ms;          /* 进入自检观察期的单调时钟 */
    uint64_t net_down_since_ms; /* 观察期内网络持续断开的起始时刻（0 表示在线） */
    uint64_t low_mem_since_ms;  /* 观察期内片内堆严重偏低的起始时刻（0 表示正常） */
    const char *fail_reason;    /* 判定 ROLLBACK 时的原因说明 */
} oih_ota_verify_t;

void oih_ota_verify_init(oih_ota_verify_t *v, bool pending, uint64_t now_ms);
oih_ota_verdict_t oih_ota_verify_step(oih_ota_verify_t *v, const oih_ota_health_t *h);

/* 固件侧向 /status 暴露的只读缓存（在 app_main 的片内栈上更新，httpd 线程读取时不触碰 Flash） */
const char *app_ota_state_str(void);
const char *app_ota_last_invalid_label(void);

#endif /* OIH_APP_OTA_VERIFY_H */
