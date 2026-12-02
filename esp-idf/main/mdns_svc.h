/*
 * 在局域网通告 `_openiothub-gateway._tcp`（PROTOCOL §12），用核心自带的 mDNS 响应器。
 */
#ifndef OIH_APP_MDNS_SVC_H
#define OIH_APP_MDNS_SVC_H

/* 按当前的登录信息（重新）启动通告。登录信息变化后再调用一次即可刷新 TXT 记录。
 * 未启用 CONFIG_OIH_MDNS_RESPONDER 时为空操作。 */
void mdns_svc_refresh(void);

#endif /* OIH_APP_MDNS_SVC_H */
