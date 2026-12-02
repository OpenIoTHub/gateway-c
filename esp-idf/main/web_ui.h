/*
 * 内置网页（端口同 gateway-go 的 http_service_port，默认 34323）：
 *
 *   GET  /                   状态、扫码、改 Wi-Fi
 *   GET  /DisplayQrHandler   添加网关用的二维码（SVG；?id=<RunId> 指定服务器，缺省取第一个）
 *   GET  /status             JSON：版本、链路、服务器在线状态、内存与线程栈水位
 *   GET  /scan               附近的 Wi-Fi（仅 Wi-Fi 构建）
 *   POST /wifi               保存新的 Wi-Fi 并重启
 *   POST /reprovision        重启进入配网（保留已保存的 Wi-Fi 与 token）
 *   POST /reboot             重启
 *   POST /token              添加网关 token（请求体为 token 原文）
 *   POST /token_delete       解绑（请求体为 RunId）
 *   GET  /ota  POST /ota     固件升级（CONFIG_OIH_APP_OTA）
 *   POST /factory_reset      恢复出厂
 *
 * 前两个路由与 gateway-go 一致。POST 路由在设置了 CONFIG_OIH_APP_WEB_PASSWORD 时需要
 * HTTP Basic 认证（用户名 admin）。
 */
#ifndef OIH_APP_WEB_UI_H
#define OIH_APP_WEB_UI_H

#include "esp_err.h"

esp_err_t web_ui_start(int port);

#endif /* OIH_APP_WEB_UI_H */
