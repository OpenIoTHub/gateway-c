/*
 * SoftAP 配网的强制门户（Captive Portal）纯协议逻辑：不依赖 ESP-IDF，可在宿主机直接单测。
 *
 * 负责三件事：
 *   1. DNS 劫持应答（oih_captive_dns_build_reply）：
 *      - 正确解析首条 Question，截断后续 EDNS0 OPT / Additional 记录，避免现代系统
 *        （iOS / macOS / Android / Windows / Linux）因畸形报文丢弃 DNS 应答。
 *      - A / ANY（IN / ANY）返回 SoftAP 的 IPv4 地址（TTL 10 秒，AA=1，RA=1）。
 *      - AAAA / HTTPS / SVCB / TXT / PTR 等非 A 查询返回 NOERROR + ANCOUNT=0（NODATA），
 *        避免错误返回 A 记录拖慢或破坏探测。
 *      - 对 Firefox DoH 金丝雀（use-application-dns.net）及 Apple iCloud Private Relay
 *        金丝雀（mask.icloud.com / mask-h2.icloud.com）返回 NXDOMAIN，让客户端在配网热点下
 *        回退到本地 DNS 并触发门户弹窗。
 *   2. HTTP Host 判定（oih_captive_host_is_portal）：
 *      - 判断请求是否直接发往门户地址（如 192.168.4.1 或 192.168.4.1:80）。
 *      - 对发往外域的 GET /（如 captive.apple.com、connectivity-check.ubuntu.com、
 *        networkcheck.kde.org 等）同样返回 302 跳转，确保浏览器与系统探测页地址栏落到门户 IP。
 *   3. RFC 8908 Captive Portal API（/capport）Accept 判定（oih_captive_accepts_json_api）：
 *      - 区分 RFC 8908 API 客户端（返回 application/captive+json）与直接访问的浏览器
 *        （302 跳转到门户首页）。
 */
#ifndef OIH_APP_CAPTIVE_PORTAL_H
#define OIH_APP_CAPTIVE_PORTAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 根据收到的 UDP DNS 请求构造强制门户应答。
 * 允许 out == req（原地构造）。
 * 返回应答字节数；0 表示丢弃（报文过短、本身是应答或畸形）。
 */
size_t oih_captive_dns_build_reply(const uint8_t *req, size_t req_len, const uint8_t ap_ip[4],
                                   uint8_t *out, size_t out_cap);

/*
 * 判断 HTTP Host 请求头是否指向当前门户地址（ap_ip 或 ap_ip:80，允许首尾空白）。
 * host 为 NULL 或空串（HTTP/1.0）时返回 1（视为直接访问门户）。
 * 返回 1 表示是门户主机，0 表示是外域（应返回 302 跳转）。
 */
int oih_captive_host_is_portal(const char *host, const char *ap_ip);

/*
 * 判断对 /capport（RFC 8908 Captive Portal API）的请求是否应返回 application/captive+json。
 * Accept 含 application/captive+json，或不含 text/html（含 NULL / 空串）时返回 1；
 * 浏览器直接打开（Accept 含 text/html 且不含 application/captive+json）时返回 0（应 302 跳转）。
 */
int oih_captive_accepts_json_api(const char *accept_hdr);

/*
 * 生成带 HTML 正文的 302 跳转页面（供 iOS / macOS CNA 等要求非空正文的客户端识别），
 * 写入 buf（以 '\0' 结尾）。返回写入长度（不含 '\0'）；缓冲不足时返回 0。
 */
size_t oih_captive_format_redirect_html(char *buf, size_t cap, const char *ap_ip);

/*
 * 生成 RFC 8908 application/captive+json 响应正文，写入 buf（以 '\0' 结尾）。
 * 返回写入长度（不含 '\0'）；缓冲不足时返回 0。
 */
size_t oih_captive_format_capport_json(char *buf, size_t cap, const char *ap_ip);

#ifdef __cplusplus
}
#endif

#endif /* OIH_APP_CAPTIVE_PORTAL_H */
