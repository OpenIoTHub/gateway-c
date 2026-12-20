/*
 * 在局域网通告 `_openiothub-gateway._tcp`（PROTOCOL §12），用核心自带的 mDNS 响应器。
 */
#ifndef OIH_APP_MDNS_SVC_H
#define OIH_APP_MDNS_SVC_H

#include <stdbool.h>

/* 按当前的登录信息（重新）启动通告。登录信息变化后再调用一次即可刷新 TXT 记录。
 * 若当前处于低内存或高内存任务暂停期，则仅记录需要启动，待恢复时再启动。
 * 未启用 CONFIG_OIH_MDNS_RESPONDER 时为空操作。 */
void mdns_svc_refresh(void);

/* 运行期暂时关闭非关键的局域网 mDNS 通告（释放约 11 KiB 片内堆、1 个线程与 1 个 UDP 套接字），
 * 供无 PSRAM 设备执行 OTA / 固件检查 / 云端登录 / BLE 等高内存操作时让路；支持嵌套引用计数。 */
void mdns_svc_suspend(const char *reason);
void mdns_svc_resume(void);

/* 低内存水位自动让路开关：片内空闲偏低时关闭 mDNS 通告，恢复充裕后自动重启。 */
void mdns_svc_set_low_mem(bool low);
bool mdns_svc_is_running(void);

#endif /* OIH_APP_MDNS_SVC_H */
