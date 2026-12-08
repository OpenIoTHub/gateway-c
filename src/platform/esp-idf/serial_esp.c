/*
 * 串口（ConnectSerialPort）的 ESP32 实现：把端口名映射到硬件 UART。
 *
 *   端口名取末尾的数字作为 UART 编号："UART1"、"uart1"、"/dev/uart/1"、"1" 都指 UART1。
 *   引脚由 Kconfig 给出（CONFIG_OIH_SERIAL_UARTn_*），-1 表示保持芯片的默认引脚。
 *   作为日志控制台的 UART 不允许被打开。
 *
 * 支持波特率、数据位、停止位、校验、RTS/CTS 流控、最小读取量与字符间超时；RS485 相关选项未实现。
 * 关闭 CONFIG_OIH_SERIAL 时本文件只提供返回"不支持"的桩，不链接 UART 驱动。
 */
#include "oih/oih_pal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_OIH_SERIAL

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "soc/soc_caps.h"

#define SERIAL_SLICE_MS 200

#ifndef CONFIG_OIH_SERIAL_RX_BUF
#define CONFIG_OIH_SERIAL_RX_BUF 1024
#endif

struct oih_serial {
    uart_port_t port;
    int closed; /* 原子访问 */
    uint32_t min_read;
    uint32_t inter_char_ms;
};

typedef struct {
    int tx, rx, rts, cts;
} uart_pins_t;

/* 端口的引脚配置；返回 false 表示该端口未开放给串口透传 */
static bool pins_for_port(int port, uart_pins_t *pins)
{
    switch (port) {
#if CONFIG_OIH_SERIAL_UART0
    case 0:
        pins->tx = CONFIG_OIH_SERIAL_UART0_TX_GPIO;
        pins->rx = CONFIG_OIH_SERIAL_UART0_RX_GPIO;
        pins->rts = CONFIG_OIH_SERIAL_UART0_RTS_GPIO;
        pins->cts = CONFIG_OIH_SERIAL_UART0_CTS_GPIO;
        return true;
#endif
#if CONFIG_OIH_SERIAL_UART1
    case 1:
        pins->tx = CONFIG_OIH_SERIAL_UART1_TX_GPIO;
        pins->rx = CONFIG_OIH_SERIAL_UART1_RX_GPIO;
        pins->rts = CONFIG_OIH_SERIAL_UART1_RTS_GPIO;
        pins->cts = CONFIG_OIH_SERIAL_UART1_CTS_GPIO;
        return true;
#endif
#if CONFIG_OIH_SERIAL_UART2
    case 2:
        pins->tx = CONFIG_OIH_SERIAL_UART2_TX_GPIO;
        pins->rx = CONFIG_OIH_SERIAL_UART2_RX_GPIO;
        pins->rts = CONFIG_OIH_SERIAL_UART2_RTS_GPIO;
        pins->cts = CONFIG_OIH_SERIAL_UART2_CTS_GPIO;
        return true;
#endif
    default:
        (void)pins;
        return false;
    }
}

/* 取端口名末尾的十进制数；没有数字返回 -1 */
static int parse_port(const char *name)
{
    size_t len = name ? strlen(name) : 0;
    size_t i = len;
    int v = 0, mul = 1;

    while (i > 0 && isdigit((unsigned char)name[i - 1])) {
        i--;
    }
    if (i == len || len - i > 3) {
        return -1;
    }
    for (len = strlen(name); len > i; len--) {
        v += (name[len - 1] - '0') * mul;
        mul *= 10;
    }
    return v;
}

static void set_err(char *err, size_t cap, const char *fmt, const char *name, int num)
{
    if (err && cap > 0) {
        snprintf(err, cap, fmt, name, num);
    }
}

oih_serial_t *oih_serial_open(const oih_serial_opts_t *o, char *err, size_t errcap)
{
    uart_config_t cfg;
    uart_pins_t pins;
    oih_serial_t *s;
    int port = parse_port(o->port_name);
    const char *name = o->port_name ? o->port_name : "";
    esp_err_t rc;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (port < 0 || port >= SOC_UART_HP_NUM) {
        set_err(err, errcap, "open %s: no such UART (this chip has UART0..UART%d)", name, SOC_UART_HP_NUM - 1);
        return NULL;
    }
#if CONFIG_ESP_CONSOLE_UART
    if (port == CONFIG_ESP_CONSOLE_UART_NUM) {
        set_err(err, errcap, "open %s: UART%d is the log console", name, port);
        return NULL;
    }
#endif
    if (!pins_for_port(port, &pins)) {
        set_err(err, errcap, "open %s: UART%d is not enabled in the firmware configuration", name, port);
        return NULL;
    }
    if (o->baud_rate == 0) {
        set_err(err, errcap, "open %s: invalid baud rate %d", name, 0);
        return NULL;
    }
    if (uart_is_driver_installed((uart_port_t)port)) {
        set_err(err, errcap, "open %s: UART%d is busy", name, port);
        return NULL;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.baud_rate = (int)o->baud_rate;
    cfg.data_bits = o->data_bits == 5   ? UART_DATA_5_BITS
                    : o->data_bits == 6 ? UART_DATA_6_BITS
                    : o->data_bits == 7 ? UART_DATA_7_BITS
                                        : UART_DATA_8_BITS;
    cfg.stop_bits = o->stop_bits == 2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1;
    cfg.parity = o->parity == 1 ? UART_PARITY_ODD : o->parity == 2 ? UART_PARITY_EVEN : UART_PARITY_DISABLE;
    cfg.flow_ctrl = o->rtscts ? UART_HW_FLOWCTRL_CTS_RTS : UART_HW_FLOWCTRL_DISABLE;
    cfg.rx_flow_ctrl_thresh = 122; /* 硬件 FIFO（128 字节）将满时拉高 RTS */
    cfg.source_clk = UART_SCLK_DEFAULT;

    /* 发送不设软件缓冲：uart_write_bytes 阻塞到数据进入硬件 FIFO */
    rc = uart_driver_install((uart_port_t)port, CONFIG_OIH_SERIAL_RX_BUF, 0, 0, NULL, 0);
    if (rc == ESP_OK) {
        rc = uart_param_config((uart_port_t)port, &cfg);
        if (rc == ESP_OK) {
            rc = uart_set_pin((uart_port_t)port, pins.tx, pins.rx, o->rtscts ? pins.rts : UART_PIN_NO_CHANGE,
                              o->rtscts ? pins.cts : UART_PIN_NO_CHANGE);
        }
        if (rc != ESP_OK) {
            uart_driver_delete((uart_port_t)port);
        }
    }
    if (rc != ESP_OK) {
        set_err(err, errcap, "configure %s: esp_err 0x%x", name, (int)rc);
        return NULL;
    }
    s = (oih_serial_t *)calloc(1, sizeof(*s));
    if (!s) {
        uart_driver_delete((uart_port_t)port);
        set_err(err, errcap, "open %s: out of memory (%d)", name, 0);
        return NULL;
    }
    s->port = (uart_port_t)port;
    s->min_read = o->min_read_size;
    s->inter_char_ms = o->inter_char_timeout_ms;
    return s;
}

static int serial_closed(const oih_serial_t *s)
{
    return __atomic_load_n(&s->closed, __ATOMIC_ACQUIRE);
}

/* 等到至少有 1 字节可读并读出它。返回 1 / OIH_TIMEOUT / OIH_ERR。 */
static int read_first_byte(oih_serial_t *s, uint8_t *dst, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int slice = SERIAL_SLICE_MS, n;
        TickType_t ticks;

        if (serial_closed(s)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            uint64_t left = now >= deadline ? 0 : deadline - now;
            if (left < (uint64_t)slice) {
                slice = (int)left;
            }
        }
        ticks = pdMS_TO_TICKS(slice);
        if (ticks == 0 && slice > 0) {
            ticks = 1;
        }
        n = uart_read_bytes(s->port, dst, 1, ticks);
        if (n < 0) {
            return OIH_ERR;
        }
        if (n > 0) {
            return 1;
        }
        if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
            return OIH_TIMEOUT;
        }
    }
}

int oih_serial_read(oih_serial_t *s, void *buf, size_t len, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    size_t want = s->min_read > 1 ? s->min_read : 1;

    if (len == 0) {
        return 0;
    }
    if (want > len) {
        want = len;
    }
    while (got < want) {
        /* 首字节按调用者的超时等；之后按字符间超时等（未设置则一直等到凑够最小读取量） */
        int t = got == 0 ? timeout_ms : (s->inter_char_ms > 0 ? (int)s->inter_char_ms : -1);
        size_t avail = 0;
        int rc = read_first_byte(s, p + got, t);

        if (rc == OIH_TIMEOUT && got > 0) {
            break;
        }
        if (rc != 1) {
            return rc;
        }
        got++;
        /* 把驱动缓冲里已有的数据一并取走（不等待） */
        if (got < len && uart_get_buffered_data_len(s->port, &avail) == ESP_OK && avail > 0) {
            int n;
            if (avail > len - got) {
                avail = len - got;
            }
            n = uart_read_bytes(s->port, p + got, (uint32_t)avail, 0);
            if (n > 0) {
                got += (size_t)n;
            }
        }
    }
    return (int)got;
}

int oih_serial_write(oih_serial_t *s, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;

    /* 分块写：每块之间检查是否已被 shutdown（启用硬件流控且对端不放行时，单块仍可能长时间阻塞） */
    while (sent < len) {
        size_t chunk = len - sent > 256 ? 256 : len - sent;
        int n;
        if (serial_closed(s)) {
            return OIH_ERR;
        }
        n = uart_write_bytes(s->port, p + sent, chunk);
        if (n <= 0) {
            return OIH_ERR;
        }
        sent += (size_t)n;
    }
    return (int)len;
}

void oih_serial_shutdown(oih_serial_t *s)
{
    __atomic_store_n(&s->closed, 1, __ATOMIC_RELEASE);
}

void oih_serial_close(oih_serial_t *s)
{
    if (s) {
        uart_driver_delete(s->port);
        free(s);
    }
}

/* serialList（PROTOCOL §6.7）：配置里开放、又不是日志控制台的 UART，名字是 "uart1" 这样。
 * 不是 USB 设备，除名字以外的字段留空。正被 ConnectSerialPort 占着的口照样列出 */
int oih_serial_list(oih_serial_port_fn fn, void *user)
{
    oih_serial_port_t port;
    uart_pins_t pins;
    int i, count = 0;

    for (i = 0; i < SOC_UART_HP_NUM; i++) {
#if CONFIG_ESP_CONSOLE_UART
        if (i == CONFIG_ESP_CONSOLE_UART_NUM) {
            continue;
        }
#endif
        if (!pins_for_port(i, &pins)) {
            continue;
        }
        memset(&port, 0, sizeof(port));
        snprintf(port.name, sizeof(port.name), "uart%d", i);
        fn(&port, user);
        count++;
    }
    return count;
}

#else /* !CONFIG_OIH_SERIAL */

struct oih_serial {
    int unused;
};

oih_serial_t *oih_serial_open(const oih_serial_opts_t *o, char *err, size_t errcap)
{
    (void)o;
    if (err && errcap > 0) {
        snprintf(err, errcap, "serial ports are disabled in this firmware");
    }
    return NULL;
}

int oih_serial_read(oih_serial_t *s, void *buf, size_t len, int timeout_ms)
{
    (void)s;
    (void)buf;
    (void)len;
    (void)timeout_ms;
    return OIH_ERR;
}

int oih_serial_write(oih_serial_t *s, const void *buf, size_t len)
{
    (void)s;
    (void)buf;
    (void)len;
    return OIH_ERR;
}

void oih_serial_shutdown(oih_serial_t *s)
{
    (void)s;
}

void oih_serial_close(oih_serial_t *s)
{
    (void)s;
}

/* 这时能力清单里没有 serial，serialList 回 Unknown service type，不会走到这里 */
int oih_serial_list(oih_serial_port_fn fn, void *user)
{
    (void)fn;
    (void)user;
    return 0;
}

#endif /* CONFIG_OIH_SERIAL */
