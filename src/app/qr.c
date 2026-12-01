#include "qr.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qrcodegen.h"

/* 网关链接很短；版本 12（Low 纠错可容纳约 360 字节）绰绰有余 */
#define QR_MAX_VERSION 12
#define QR_BORDER      4

void qr_gateway_url(const char *run_id, const char *host, char *out, size_t cap)
{
    if (!host || host[0] == '\0' || strcmp(host, QR_STD_HOST) == 0) {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s", run_id);
    } else {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s&host=%s", run_id, host);
    }
}

static bool qr_encode(const char *text, uint8_t *qrcode)
{
    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    return qrcodegen_encodeText(text, temp, qrcode, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                                qrcodegen_Mask_AUTO, true);
}

/* 含静区的位图取值：静区与界外为浅色 */
static bool module_at(const uint8_t *qrcode, int size, int x, int y)
{
    x -= QR_BORDER;
    y -= QR_BORDER;
    if (x < 0 || y < 0 || x >= size || y >= size) {
        return false;
    }
    return qrcodegen_getModule(qrcode, x, y);
}

int qr_print_small(const char *text, FILE *out)
{
    uint8_t qrcode[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    int size, dim, x, y;

    if (!qr_encode(text, qrcode)) {
        return -1;
    }
    size = qrcodegen_getSize(qrcode);
    dim = size + 2 * QR_BORDER;
    /* 每个字符表示上下两个模块 */
    for (y = 0; y + 1 < dim; y += 2) {
        for (x = 0; x < dim; x++) {
            bool top = module_at(qrcode, size, x, y);
            bool bottom = module_at(qrcode, size, x, y + 1);
            if (top == bottom) {
                fputs(top ? " " : "\xE2\x96\x88", out); /* █ */
            } else {
                fputs(top ? "\xE2\x96\x84" : "\xE2\x96\x80", out); /* ▄ / ▀ */
            }
        }
        fputc('\n', out);
    }
    if (dim % 2 == 1) {
        /* 行数为奇数时最后一行单独处理 */
        for (x = 0; x < dim; x++) {
            fputs(module_at(qrcode, size, x, dim - 1) ? " " : "\xE2\x96\x80", out);
        }
        fputc('\n', out);
    }
    return 0;
}

char *qr_render_svg(const char *text, int size_px)
{
    uint8_t qrcode[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    int size, dim, x, y, n;
    size_t cap, off;
    char *svg;

    if (!qr_encode(text, qrcode)) {
        return NULL;
    }
    size = qrcodegen_getSize(qrcode);
    dim = size + 2 * QR_BORDER;
    /* 每个深色模块 "M%d,%dh1v1h-1z" 最长约 18 字节 */
    cap = 512 + (size_t)size * (size_t)size * 18;
    svg = (char *)malloc(cap);
    if (!svg) {
        return NULL;
    }
    n = snprintf(svg, cap,
                 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                 "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%d\" height=\"%d\" viewBox=\"0 0 %d %d\" "
                 "shape-rendering=\"crispEdges\">"
                 "<rect width=\"100%%\" height=\"100%%\" fill=\"#fff\"/><path fill=\"#000\" d=\"",
                 size_px, size_px, dim, dim);
    off = (size_t)n;
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            if (qrcodegen_getModule(qrcode, x, y)) {
                n = snprintf(svg + off, cap - off, "M%d,%dh1v1h-1z", x + QR_BORDER, y + QR_BORDER);
                if (n < 0 || (size_t)n >= cap - off) {
                    free(svg);
                    return NULL;
                }
                off += (size_t)n;
            }
        }
    }
    n = snprintf(svg + off, cap - off, "\"/></svg>");
    if (n < 0 || (size_t)n >= cap - off) {
        free(svg);
        return NULL;
    }
    return svg;
}

void qr_display_by_id(const char *run_id, const char *host)
{
    char url[512];
    bool std_host = !host || host[0] == '\0' || strcmp(host, QR_STD_HOST) == 0;

    qr_gateway_url(run_id, host, url, sizeof(url));
    printf("Use OpenIoTHub to scan the following QR code and add a gateway(%s)\n", run_id);
    if (qr_print_small(url, stdout) != 0) {
        printf("(failed to render QR code for %s)\n", url);
    }
    printf("\n");
    printf("If the above QR code cannot be scanned, please open the following link and scan the QR code in page:\n");
    if (std_host) {
        printf("https://api.iot-manager.iothub.cloud/v1/displayGatewayQRCodeById?id=%s\n", run_id);
    } else {
        printf("https://api.iot-manager.iothub.cloud/v1/displayGatewayQRCodeById?id=%s&host=%s\n", run_id, host);
    }
    fflush(stdout);
}
