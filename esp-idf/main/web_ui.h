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
 *   POST /token              添加网关 token（请求体为 token 原文），并改用它登录
 *   POST /token_delete       删除一份已保存的配置（请求体为 RunId）
 *   POST /config_use         改用已保存的配置登录（旧的退出登录但仍保留）
 *   POST /cloud_login        向管理后端申请一份新配置并登录
 *   GET  /ota  POST /ota     固件升级（CONFIG_OIH_APP_OTA）：上传，或由设备从发布站点下载
 *   GET  /api/firmware       对照发布站点，JSON：current / latest / update。联网检查在后台做，立即返回
 *                            上一次的结果；检查还在进行时带 checking: true，稍后再问
 *   GET  /ota/progress       正在进行的下载或写入。没有进行中的任务时 busy 为 false
 *   POST /ota/fetch          下载发布固件并写入。应答是一行一个 JSON 的进度
 *                            （check / download / downloaded / write / done / error）
 *   GET  /api/services       内置可扩展服务列表、运行状态与配置（ESPCAM、迷你 NAS 等）
 *   GET  /api/services/espcam ESPCAM 服务状态、配置与开发板预设
 *   POST /api/services/espcam 保存并应用 ESPCAM 开关、端口、名称与 GPIO 引脚配置
 *   GET  /api/services/nas   迷你 NAS 服务状态、配置与开发板预设
 *   POST /api/services/nas   保存并应用迷你 NAS 开关、后端（TFCard/USB）、端口与 GPIO 引脚配置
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
