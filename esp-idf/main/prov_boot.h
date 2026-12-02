/*
 * 跨重启的配网请求。标志放在 RTC 内存里，只有软件重启后才承认，
 * 避免上电时的随机值被当成一次配网请求。
 */
#ifndef OIH_APP_PROV_BOOT_H
#define OIH_APP_PROV_BOOT_H

#include <stdint.h>

/* 用户按键或管理页：一直停在配网，直到提交。断电再开则继续用已保存的 Wi-Fi。 */
#define PROV_BOOT_USER 0x50524F55u
/* 已保存的 Wi-Fi 连不上：配网超时后重启，再试一次原来的网络。 */
#define PROV_BOOT_FALLBACK 0x50524F56u

void prov_boot_request_user(void);
void prov_boot_request_fallback(void);
/* 取出并清除标志。上电、看门狗等非软件重启返回 0。 */
uint32_t prov_boot_take(void);

#endif /* OIH_APP_PROV_BOOT_H */
