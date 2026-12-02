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
bool net_has_ip(void);
/* 当前的 IPv4 地址文本；没有地址时为空串。 */
void net_ip_str(char *buf, size_t cap);

#endif /* OIH_APP_NET_H */
