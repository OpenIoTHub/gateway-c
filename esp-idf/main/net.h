/*
 * 联网：Wi-Fi STA（正式固件）或 OpenCores 以太网（仅 QEMU 测试）。
 */
#ifndef OIH_APP_NET_H
#define OIH_APP_NET_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* 初始化 esp_netif 与默认事件循环（配网模式与正常模式都需要）。 */
void net_init(void);

/* Wi-Fi：以 STA 模式连接（断线自动重连）。pass 为空串表示开放网络。 */
esp_err_t net_wifi_start(const char *ssid, const char *pass);
/* 以太网（QEMU 的 open_eth）：DHCP 取地址。 */
esp_err_t net_eth_start(void);

/* 等到取得 IPv4 地址。timeout_ms < 0 一直等。 */
bool net_wait_ip(int timeout_ms);
/* 同上，但没关联上就每几秒再连一次，驱动停在“正在连接”时也不会停。timeout_ms < 0 一直试。 */
bool net_wait_ip_persistent(int timeout_ms);
bool net_has_ip(void);
/* 等待网络事件唤醒，或最多等待 timeout_ms 毫秒。用于主循环在地址变化或断链时立刻响应。 */
void net_wait_event(int timeout_ms);
/* 主循环里定时及网络事件唤醒后调用。
 * 覆盖本机地址/网关/DNS/IPv6 变化、TCP 黑洞、DHCP 失效、Wi-Fi 假死与出口异常，
 * 优先分级原地恢复，仅在多级恢复与多次重连均失败后重启设备。 */
void net_maintain(void);
/* 当前的 IPv4 地址文本；没有地址时为空串。 */
void net_ip_str(char *buf, size_t cap);

typedef struct {
    char kind[8]; /* "wifi"、"eth" 或 "none" */
    char ssid[33];
    int rssi;
    int channel;
    char mac[18];
    char ip[16];
} net_link_info_t;

void net_link_info(net_link_info_t *out);
/* 扫描附近 AP，返回 JSON 数组（调用者 free）。失败时为 "[]"。
 * keep_link 非 0：只扫 2.4 GHz，并在每个信道之间回到当前信道发信标，
 * 这样配网热点上已连接的手机不会因为全频段扫描而掉线。 */
char *net_wifi_scan_json(int max_ap, int keep_link);
/* 双频芯片在 Wi-Fi 已经 start 之后打开 2.4 GHz + 5 GHz。其他构建是空操作。 */
void net_wifi_apply_band_mode(void);

#endif /* OIH_APP_NET_H */
