/*
 * 配网阶段的蓝牙外围设备。正常联网后调用 prov_ble_release_unused()，
 * 把控制器占用的内存还给网关（打开网关的 ble 能力 CONFIG_OIH_BLE 时 BLE 控制器留着，由网关初始化）。
 * 没有打开 NimBLE 的构建里这些函数是空的。
 */
#ifndef OIH_APP_PROV_BLE_H
#define OIH_APP_PROV_BLE_H

#include <stddef.h>

/* 0 已开始广播；<0 不可用（配网继续走其他方式）。name 是 GAP 设备名。 */
int prov_ble_start(const char *name);
/* 有手机写过凭据时返回 1。token 可为空串。 */
int prov_ble_pending(void);
int prov_ble_take(char ssid[33], char pass[65], char *token, size_t token_cap);
void prov_ble_set_status(const char *text);
/* 手机要求扫描 Wi-Fi 时返回 1（只返回一次）。调用者扫完后用 prov_ble_scan_set 交回结果。 */
int prov_ble_scan_take(void);
/* scan_array_json 是 net_wifi_scan_json() 的输出。 */
void prov_ble_scan_set(const char *scan_array_json);
/* 正常联网路径在 esp_wifi_init 与网关创建之前调用：释放本次开机用不到的蓝牙内存。配网路径不要调用。 */
void prov_ble_release_unused(void);

#endif /* OIH_APP_PROV_BLE_H */
