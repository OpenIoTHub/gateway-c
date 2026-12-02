/*
 * 配网：SoftAP 网页，以及这份构建支持的 AirKiss / ESP-Touch、WPS、蓝牙。
 * 用户提交后把凭据写入 NVS 并重启，本函数不返回。
 */
#ifndef OIH_APP_PROVISIONING_H
#define OIH_APP_PROVISIONING_H

/* 开热点并提供配网页面；用户提交后把凭据写入 NVS 并重启，本函数不返回。
 * timeout_sec > 0 时，超过这段时间没有人提交就重启（用于"已有凭据但暂时连不上"的回退场景）。 */
void provisioning_run(int timeout_sec) __attribute__((noreturn));

#endif /* OIH_APP_PROVISIONING_H */
