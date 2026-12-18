#include "captive_portal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define DNS_HDR_LEN     12u
#define DNS_TYPE_A      1u
#define DNS_TYPE_ANY    255u
#define DNS_CLASS_IN    1u
#define DNS_CLASS_ANY   255u
#define DNS_RCODE_OK    0u
#define DNS_RCODE_FORM  1u
#define DNS_RCODE_NXDOM 3u
#define DNS_RCODE_NTIMP 4u
#define DNS_ANSWER_LEN  16u
/* 短 TTL 避免手机切回正常 Wi-Fi 后长时间命中劫持缓存，同时不为 0 避免被部分系统拒收 */
#define DNS_TTL_SEC     10u

static int ascii_tolower(int c)
{
    if (c >= 'A' && c <= 'Z') {
        return c + ('a' - 'A');
    }
    return c;
}

static int ci_contains(const char *haystack, const char *needle)
{
    size_t nlen;

    if (!haystack || !needle) {
        return 0;
    }
    nlen = strlen(needle);
    if (nlen == 0) {
        return 1;
    }
    for (; *haystack; haystack++) {
        size_t i = 0;
        while (i < nlen && haystack[i] && ascii_tolower((unsigned char)haystack[i]) == ascii_tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return 1;
        }
    }
    return 0;
}

/* 比较线格式 QNAME（无压缩指针）与点分域名（忽略大小写及末尾点）。相等返回 1。 */
static int qname_equals(const uint8_t *qname, size_t qname_len, const char *dotname)
{
    size_t pos = 0;
    const char *p = dotname;

    while (pos < qname_len) {
        uint8_t lab = qname[pos++];
        size_t i;

        if (lab == 0) {
            return (*p == '\0' || (*p == '.' && p[1] == '\0')) ? 1 : 0;
        }
        if (pos + lab > qname_len) {
            return 0;
        }
        for (i = 0; i < lab; i++) {
            if (*p == '\0' || *p == '.') {
                return 0;
            }
            if (ascii_tolower(qname[pos + i]) != ascii_tolower((unsigned char)*p)) {
                return 0;
            }
            p++;
        }
        pos += lab;
        if (pos < qname_len && qname[pos] != 0) {
            if (*p != '.') {
                return 0;
            }
            p++;
        }
    }
    return 0;
}

/* 对这些金丝雀域名返回 NXDOMAIN，让 Firefox 关闭 DoH、iOS/macOS 绕过 iCloud Private Relay。 */
static int is_bypass_canary(const uint8_t *qname, size_t qname_len)
{
    static const char *const canaries[] = {
        "use-application-dns.net",
        "mask.icloud.com",
        "mask-h2.icloud.com",
    };
    size_t i;

    for (i = 0; i < sizeof(canaries) / sizeof(canaries[0]); i++) {
        if (qname_equals(qname, qname_len, canaries[i])) {
            return 1;
        }
    }
    return 0;
}

static size_t write_err_reply(const uint8_t *req, uint8_t rcode, uint8_t *out, size_t out_cap)
{
    uint8_t rd = req[2] & 0x01u;
    uint8_t opcode = req[2] & 0x78u;

    if (out_cap < DNS_HDR_LEN) {
        return 0;
    }
    if (out != req) {
        out[0] = req[0];
        out[1] = req[1];
    }
    out[2] = (uint8_t)(0x80u | opcode | rd);
    out[3] = (uint8_t)(0x80u | (rcode & 0x0Fu));
    memset(out + 4, 0, 8);
    return DNS_HDR_LEN;
}

size_t oih_captive_dns_build_reply(const uint8_t *req, size_t req_len, const uint8_t ap_ip[4],
                                   uint8_t *out, size_t out_cap)
{
    uint8_t opcode, rd;
    uint16_t qdcount, qtype, qclass;
    size_t pos, qname_len, q_end;
    int canary;

    if (!req || !ap_ip || !out || req_len < DNS_HDR_LEN || out_cap < DNS_HDR_LEN) {
        return 0;
    }
    /* 丢弃已置 QR=1 的应答包，避免反射环路 */
    if ((req[2] & 0x80u) != 0) {
        return 0;
    }

    opcode = (uint8_t)((req[2] >> 3) & 0x0Fu);
    rd = req[2] & 0x01u;
    if (opcode != 0) {
        return write_err_reply(req, DNS_RCODE_NTIMP, out, out_cap);
    }

    qdcount = (uint16_t)(((uint16_t)req[4] << 8) | req[5]);
    if (qdcount == 0) {
        return write_err_reply(req, DNS_RCODE_FORM, out, out_cap);
    }

    /* 解析 Question 0 的 QNAME，并在其后截断（剥离 EDNS0 OPT / Additional 等尾部记录） */
    pos = DNS_HDR_LEN;
    while (pos < req_len) {
        uint8_t lab = req[pos];
        if (lab == 0) {
            pos++;
            break;
        }
        /* Question 0 不允许压缩指针或超长标签 */
        if ((lab & 0xC0u) != 0 || lab > 63u) {
            return write_err_reply(req, DNS_RCODE_FORM, out, out_cap);
        }
        pos += 1u + (size_t)lab;
        if (pos >= req_len || (pos - DNS_HDR_LEN) >= 255u) {
            return write_err_reply(req, DNS_RCODE_FORM, out, out_cap);
        }
    }
    if (pos <= DNS_HDR_LEN || req[pos - 1] != 0 || pos + 4u > req_len) {
        return write_err_reply(req, DNS_RCODE_FORM, out, out_cap);
    }

    qname_len = pos - DNS_HDR_LEN;
    qtype = (uint16_t)(((uint16_t)req[pos] << 8) | req[pos + 1]);
    qclass = (uint16_t)(((uint16_t)req[pos + 2] << 8) | req[pos + 3]);
    q_end = pos + 4u;

    if (q_end > out_cap) {
        return 0;
    }

    canary = is_bypass_canary(req + DNS_HDR_LEN, qname_len);
    if (out != req) {
        memmove(out, req, q_end);
    }

    /* QR=1, AA=1, TC=0, RD=原样, RA=1 */
    out[2] = (uint8_t)(0x84u | rd);
    out[3] = (uint8_t)(0x80u | (canary ? DNS_RCODE_NXDOM : DNS_RCODE_OK));
    out[4] = 0;
    out[5] = 1; /* QDCOUNT = 1 */
    out[6] = 0;
    out[7] = 0; /* ANCOUNT 暂为 0 */
    out[8] = 0;
    out[9] = 0; /* NSCOUNT = 0 */
    out[10] = 0;
    out[11] = 0; /* ARCOUNT = 0 */

    if (canary) {
        return q_end;
    }

    /* 仅对 A / ANY（且 IN / ANY）返回 IPv4 应答；AAAA / HTTPS / SVCB 等返回 NOERROR + ANCOUNT=0 */
    if ((qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY) &&
        (qclass == DNS_CLASS_IN || qclass == DNS_CLASS_ANY)) {
        uint8_t *ans;

        if (q_end + DNS_ANSWER_LEN > out_cap) {
            return 0;
        }
        ans = out + q_end;
        ans[0] = 0xC0u;
        ans[1] = 0x0Cu; /* 指向偏移 12 的 QNAME */
        ans[2] = 0x00u;
        ans[3] = 0x01u; /* TYPE = A */
        ans[4] = 0x00u;
        ans[5] = 0x01u; /* CLASS = IN */
        ans[6] = (uint8_t)((DNS_TTL_SEC >> 24) & 0xFFu);
        ans[7] = (uint8_t)((DNS_TTL_SEC >> 16) & 0xFFu);
        ans[8] = (uint8_t)((DNS_TTL_SEC >> 8) & 0xFFu);
        ans[9] = (uint8_t)(DNS_TTL_SEC & 0xFFu);
        ans[10] = 0x00u;
        ans[11] = 0x04u; /* RDLENGTH = 4 */
        ans[12] = ap_ip[0];
        ans[13] = ap_ip[1];
        ans[14] = ap_ip[2];
        ans[15] = ap_ip[3];
        out[7] = 1; /* ANCOUNT = 1 */
        return q_end + DNS_ANSWER_LEN;
    }

    return q_end;
}

int oih_captive_host_is_portal(const char *host, const char *ap_ip)
{
    size_t ip_len, len;

    if (!ap_ip || ap_ip[0] == '\0') {
        return 1;
    }
    if (!host) {
        return 1;
    }
    while (*host && isspace((unsigned char)*host)) {
        host++;
    }
    len = strlen(host);
    while (len > 0 && isspace((unsigned char)host[len - 1])) {
        len--;
    }
    if (len == 0) {
        return 1;
    }
    ip_len = strlen(ap_ip);
    if (len == ip_len && memcmp(host, ap_ip, ip_len) == 0) {
        return 1;
    }
    if (len == ip_len + 3u && memcmp(host, ap_ip, ip_len) == 0 && memcmp(host + ip_len, ":80", 3u) == 0) {
        return 1;
    }
    return 0;
}

int oih_captive_accepts_json_api(const char *accept_hdr)
{
    if (!accept_hdr || accept_hdr[0] == '\0') {
        return 1;
    }
    if (ci_contains(accept_hdr, "application/captive+json")) {
        return 1;
    }
    if (ci_contains(accept_hdr, "text/html")) {
        return 0;
    }
    return 1;
}

size_t oih_captive_format_redirect_html(char *buf, size_t cap, const char *ap_ip)
{
    int n;

    if (!buf || cap == 0 || !ap_ip || ap_ip[0] == '\0') {
        return 0;
    }
    /* 正文不出现 "Success" 字样，避免 Apple CNA 误判为已联网 */
    n = snprintf(buf, cap,
                 "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                 "<meta http-equiv=\"refresh\" content=\"0;url=http://%s/\">"
                 "<title>OpenIoTHub</title></head>"
                 "<body><p>Redirecting to <a href=\"http://%s/\">http://%s/</a></p></body></html>",
                 ap_ip, ap_ip, ap_ip);
    if (n < 0 || (size_t)n >= cap) {
        return 0;
    }
    return (size_t)n;
}

size_t oih_captive_format_capport_json(char *buf, size_t cap, const char *ap_ip)
{
    int n;

    if (!buf || cap == 0 || !ap_ip || ap_ip[0] == '\0') {
        return 0;
    }
    n = snprintf(buf, cap, "{\"captive\":true,\"user-portal-url\":\"http://%s/\"}", ap_ip);
    if (n < 0 || (size_t)n >= cap) {
        return 0;
    }
    return (size_t)n;
}
