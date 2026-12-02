/*
 * 内置网页（端口同 gateway-go 的 http_service_port，默认 34323）：
 *
 *   GET  /                   状态与扫码页
 *   GET  /DisplayQrHandler   添加网关用的二维码（SVG；?id=<RunId> 指定服务器，缺省取第一个）
 *   GET  /status             JSON：版本、服务器在线状态、内存与线程栈水位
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
