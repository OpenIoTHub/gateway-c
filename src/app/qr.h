/*
 * 添加网关用的二维码（PROTOCOL §12）：内容生成、终端渲染、SVG 渲染。
 */
#ifndef OIH_APP_QR_H
#define OIH_APP_QR_H

#include <stddef.h>
#include <stdio.h>

#define QR_STD_HOST "guonei.servers.iothub.cloud"

/* 二维码内容：服务器为官方国内服务器或为空时只带 id，否则追加 host。 */
void qr_gateway_url(const char *run_id, const char *host, char *out, size_t cap);

/* 用半高块字符在终端打印二维码（与 go-qrcode 的 ToSmallString(false) 同样的画法：
 * 深色模块为空格、浅色模块为实心块，适合深色背景的终端）。0 成功。 */
int qr_print_small(const char *text, FILE *out);

/* 渲染为 SVG（调用者 free），失败返回 NULL。size_px 为图片边长。 */
char *qr_render_svg(const char *text, int size_px);

/* 与 gateway-go 的 DisplayQRCodeById 相同的输出：提示语 + 二维码 + 备用链接。 */
void qr_display_by_id(const char *run_id, const char *host);

#endif /* OIH_APP_QR_H */
