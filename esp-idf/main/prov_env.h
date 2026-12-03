/*
 * 这颗芯片、这份构建实际能用的配网方式。
 * 蓝牙 UUID 与 prov_ble.c 里的 GATT 服务是同一组数。
 */
#ifndef OIH_APP_PROV_ENV_H
#define OIH_APP_PROV_ENV_H

#include <stddef.h>

/* 4f494801-b5a3-4f91-a259-8e8389d10c01 / …4802… 凭据 / …4803… 状态 / …4804… 信息 / …4805… Wi-Fi 列表。
 * 各特征的内容见 prov_ble_proto.h。 */
#define PROV_BLE_SVC_UUID_STR  "4f494801-b5a3-4f91-a259-8e8389d10c01"
#define PROV_BLE_CHR_UUID_STR  "4f494802-b5a3-4f91-a259-8e8389d10c01"
#define PROV_BLE_STAT_UUID_STR "4f494803-b5a3-4f91-a259-8e8389d10c01"
#define PROV_BLE_INFO_UUID_STR "4f494804-b5a3-4f91-a259-8e8389d10c01"
#define PROV_BLE_SCAN_UUID_STR "4f494805-b5a3-4f91-a259-8e8389d10c01"

/* SoftAP 名称，例如 OIH-Gateway-A1B2。 */
void prov_ap_name(char *buf, size_t cap);
/* "2.4"、"2.4+5" 或空串（没有 Wi-Fi 的构建）。 */
const char *prov_env_band(void);
/* 写入方法名（"softap"、"airkiss"、"esptouch"、"wps"、"ble"），返回个数。 */
int prov_env_methods(const char **out, int max);
const char *prov_env_ble_service(void);
const char *prov_env_ble_char(void);

#endif /* OIH_APP_PROV_ENV_H */
