/*
 * 串口（termios）：ConnectSerialPort 的 POSIX 实现。
 * 参数含义对齐 jacobsa/go-serial 的 OpenOptions；RS485 相关选项未实现。
 *
 * 串口列表（serialList）：Linux 读 /sys/class/tty，USB 串口往上找 USB 设备的描述符；
 * macOS 列 /dev/cu.*；其他 BSD 列 /dev 下的 callout 设备。都不打开串口。
 */
#if !defined(_GNU_SOURCE) && defined(__linux__)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "oih/oih_pal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define SERIAL_POLL_SLICE_MS 200

struct oih_serial {
    int fd;
    int closed; /* 原子访问 */
    uint32_t min_read;
    uint32_t inter_char_ms;
};

static int baud_to_speed(uint32_t baud, speed_t *out)
{
    switch (baud) {
    case 50: *out = B50; return 0;
    case 75: *out = B75; return 0;
    case 110: *out = B110; return 0;
    case 134: *out = B134; return 0;
    case 150: *out = B150; return 0;
    case 200: *out = B200; return 0;
    case 300: *out = B300; return 0;
    case 600: *out = B600; return 0;
    case 1200: *out = B1200; return 0;
    case 1800: *out = B1800; return 0;
    case 2400: *out = B2400; return 0;
    case 4800: *out = B4800; return 0;
    case 9600: *out = B9600; return 0;
    case 19200: *out = B19200; return 0;
    case 38400: *out = B38400; return 0;
    case 57600: *out = B57600; return 0;
    case 115200: *out = B115200; return 0;
    case 230400: *out = B230400; return 0;
#ifdef B460800
    case 460800: *out = B460800; return 0;
#endif
#ifdef B500000
    case 500000: *out = B500000; return 0;
#endif
#ifdef B576000
    case 576000: *out = B576000; return 0;
#endif
#ifdef B921600
    case 921600: *out = B921600; return 0;
#endif
#ifdef B1000000
    case 1000000: *out = B1000000; return 0;
#endif
#ifdef B1500000
    case 1500000: *out = B1500000; return 0;
#endif
#ifdef B2000000
    case 2000000: *out = B2000000; return 0;
#endif
#ifdef B3000000
    case 3000000: *out = B3000000; return 0;
#endif
#ifdef B4000000
    case 4000000: *out = B4000000; return 0;
#endif
    default:
        break;
    }
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    /* BSD 系的 speed_t 就是波特率数值，非标准速率交给驱动判断 */
    *out = (speed_t)baud;
    return 0;
#else
    return -1;
#endif
}

oih_serial_t *oih_serial_open(const oih_serial_opts_t *o, char *err, size_t errcap)
{
    struct termios tio;
    speed_t speed;
    oih_serial_t *s;
    int fd;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!o->port_name || !o->port_name[0]) {
        if (err) {
            snprintf(err, errcap, "empty port name");
        }
        return NULL;
    }
    if (baud_to_speed(o->baud_rate, &speed) != 0) {
        if (err) {
            snprintf(err, errcap, "unsupported baud rate %u", (unsigned)o->baud_rate);
        }
        return NULL;
    }
    fd = open(o->port_name, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (err) {
            snprintf(err, errcap, "open %s: %s", o->port_name, strerror(errno));
        }
        return NULL;
    }
    if (tcgetattr(fd, &tio) != 0) {
        if (err) {
            snprintf(err, errcap, "tcgetattr: %s", strerror(errno));
        }
        close(fd);
        return NULL;
    }
    /* 原始模式 */
    tio.c_iflag &= (tcflag_t) ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= (tcflag_t)~OPOST;
    tio.c_lflag &= (tcflag_t) ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= (tcflag_t) ~(CSIZE | PARENB | PARODD | CSTOPB);
#ifdef CRTSCTS
    tio.c_cflag &= (tcflag_t)~CRTSCTS;
#endif
    tio.c_cflag |= (tcflag_t)(CLOCAL | CREAD);
    switch (o->data_bits) {
    case 5: tio.c_cflag |= CS5; break;
    case 6: tio.c_cflag |= CS6; break;
    case 7: tio.c_cflag |= CS7; break;
    default: tio.c_cflag |= CS8; break;
    }
    if (o->stop_bits == 2) {
        tio.c_cflag |= CSTOPB;
    }
    if (o->parity == 1) {
        tio.c_cflag |= (tcflag_t)(PARENB | PARODD);
    } else if (o->parity == 2) {
        tio.c_cflag |= PARENB;
    }
#ifdef CRTSCTS
    if (o->rtscts) {
        tio.c_cflag |= CRTSCTS;
    }
#endif
    /* 描述符是非阻塞的，等待由 poll 完成 */
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (cfsetispeed(&tio, speed) != 0 || cfsetospeed(&tio, speed) != 0 || tcsetattr(fd, TCSANOW, &tio) != 0) {
        if (err) {
            snprintf(err, errcap, "configure %s: %s", o->port_name, strerror(errno));
        }
        close(fd);
        return NULL;
    }
    s = (oih_serial_t *)calloc(1, sizeof(*s));
    if (!s) {
        close(fd);
        return NULL;
    }
    s->fd = fd;
    s->min_read = o->min_read_size;
    s->inter_char_ms = o->inter_char_timeout_ms;
    return s;
}

static int serial_wait(oih_serial_t *s, short events, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct pollfd pfd;
        int slice = SERIAL_POLL_SLICE_MS, pr;

        if (__atomic_load_n(&s->closed, __ATOMIC_ACQUIRE)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            uint64_t left = now >= deadline ? 0 : deadline - now;
            if (left < (uint64_t)slice) {
                slice = (int)left;
            }
        }
        pfd.fd = s->fd;
        pfd.events = events;
        pfd.revents = 0;
        pr = poll(&pfd, 1, slice);
        if (pr < 0 && errno != EINTR) {
            return OIH_ERR;
        }
        if (pr > 0) {
            return (pfd.revents & POLLNVAL) ? OIH_ERR : OIH_OK;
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

    if (want > len) {
        want = len;
    }
    while (got < want) {
        /* 首字节按调用者的超时等；之后按字符间超时等（未设置则一直等到凑够最小读取量） */
        int t = got == 0 ? timeout_ms : (s->inter_char_ms > 0 ? (int)s->inter_char_ms : -1);
        int rc = serial_wait(s, POLLIN, t);
        ssize_t n;
        if (rc == OIH_TIMEOUT && got > 0) {
            break;
        }
        if (rc != OIH_OK) {
            return rc;
        }
        n = read(s->fd, p + got, len - got);
        if (n > 0) {
            got += (size_t)n;
        } else if (n == 0) {
            return got > 0 ? (int)got : 0; /* 设备被拔出 */
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            return OIH_ERR;
        }
    }
    return (int)got;
}

int oih_serial_write(oih_serial_t *s, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(s->fd, p + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (serial_wait(s, POLLOUT, -1) != OIH_OK) {
                return OIH_ERR;
            }
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return OIH_ERR;
        }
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
        close(s->fd);
        free(s);
    }
}

/* ---------------- 串口列表（PROTOCOL §6.7） ---------------- */

static bool has_prefix(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

#if defined(__linux__)

/* 与 pyserial 的 list_ports_linux 相同的设备名前缀（Home Assistant 用它列串口） */
static const char *const k_tty_prefixes[] = { "ttyS", "ttyUSB", "ttyXRUSB", "ttyACM", "ttyAMA", "rfcomm", "ttyAP", "ttyGS" };

/* sysfs 里一个属性文件的第一行（去掉行尾）；读不到时为空串 */
static void sysfs_read(const char *dir, const char *attr, char *out, size_t cap)
{
    char path[PATH_MAX + 32];
    FILE *f;
    size_t n;

    out[0] = '\0';
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    f = fopen(path, "r");
    if (!f) {
        return;
    }
    if (!fgets(out, (int)cap, f)) {
        out[0] = '\0';
    }
    fclose(f);
    n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
        out[--n] = '\0';
    }
}

/* 符号链接最终指向的目录名，例如 .../subsystem → "usb-serial" */
static void link_basename(const char *link, char *out, size_t cap)
{
    char real[PATH_MAX];
    const char *b;

    out[0] = '\0';
    if (!realpath(link, real)) {
        return;
    }
    b = strrchr(real, '/');
    snprintf(out, cap, "%s", b ? b + 1 : real);
}

static void parent_dir(char *path)
{
    char *slash = strrchr(path, '/');
    if (slash && slash != path) {
        *slash = '\0';
    }
}

/* sysfs 的 idVendor 是小写十六进制 */
static void hex4_upper(const char *in, char out[5])
{
    size_t i;

    out[0] = '\0';
    if (strlen(in) != 4) {
        return;
    }
    for (i = 0; i < 4; i++) {
        if (!isxdigit((unsigned char)in[i])) {
            out[0] = '\0';
            return;
        }
        out[i] = (char)toupper((unsigned char)in[i]);
    }
    out[4] = '\0';
}

int oih_serial_list(oih_serial_port_fn fn, void *user)
{
    DIR *d = opendir("/sys/class/tty");
    struct dirent *e;
    int count = 0;

    if (!d) {
        return OIH_ERR;
    }
    while ((e = readdir(d)) != NULL) {
        char link[PATH_MAX + 32], dev[PATH_MAX], usb[PATH_MAX], subsystem[64], hex[16];
        oih_serial_port_t port;
        struct stat st;
        bool known = false;
        size_t i;

        for (i = 0; i < sizeof(k_tty_prefixes) / sizeof(k_tty_prefixes[0]) && !known; i++) {
            known = has_prefix(e->d_name, k_tty_prefixes[i]);
        }
        if (!known) {
            continue;
        }
        memset(&port, 0, sizeof(port));
        snprintf(port.name, sizeof(port.name), "/dev/%s", e->d_name);
        if (stat(port.name, &st) != 0 || !S_ISCHR(st.st_mode)) {
            continue;
        }
        snprintf(link, sizeof(link), "/sys/class/tty/%s/device", e->d_name);
        if (!realpath(link, dev)) {
            continue; /* 没有 device 的是虚拟终端 */
        }
        snprintf(link, sizeof(link), "%s/subsystem", dev);
        link_basename(link, subsystem, sizeof(subsystem));
        /* 与 pyserial 一样不列 platform 总线上的口：多数是 8250 驱动预留、并不存在的 ttyS。
         * 要确认它们在不在得打开设备读 TIOCGSERIAL，列表不打开串口 */
        if (strcmp(subsystem, "platform") == 0) {
            continue;
        }
        usb[0] = '\0';
        if (strcmp(subsystem, "usb-serial") == 0) {
            snprintf(usb, sizeof(usb), "%s", dev); /* ttyUSB：device 是接口下面的端口 */
            parent_dir(usb);
        } else if (strcmp(subsystem, "usb") == 0) {
            snprintf(usb, sizeof(usb), "%s", dev); /* ttyACM：device 就是接口 */
        }
        if (usb[0]) {
            parent_dir(usb); /* 接口的上一级是 USB 设备，描述符在那里 */
            sysfs_read(usb, "idVendor", hex, sizeof(hex));
            hex4_upper(hex, port.vid);
            sysfs_read(usb, "idProduct", hex, sizeof(hex));
            hex4_upper(hex, port.pid);
            sysfs_read(usb, "product", port.description, sizeof(port.description));
            sysfs_read(usb, "manufacturer", port.manufacturer, sizeof(port.manufacturer));
            sysfs_read(usb, "serial", port.serial_number, sizeof(port.serial_number));
        }
        fn(&port, user);
        count++;
    }
    closedir(d);
    return count;
}

#else /* !__linux__ */

#if defined(__APPLE__)
/* callout 设备：打开时不等 DCD */
static const char *const k_dev_prefixes[] = { "cu." };
#define DEV_SKIP_DOTTED false
#else
/* FreeBSD 的 cuaU / cuau，OpenBSD 的 cuaU / cua0，NetBSD 的 dtyU / dty0。
 * FreeBSD 另有 cuau0.init、cuau0.lock 这样的控制设备，名字里带点的不算 */
static const char *const k_dev_prefixes[] = { "cuaU", "cuau", "cua0", "dtyU", "dty0" };
#define DEV_SKIP_DOTTED true
#endif

/* 拿不到 USB 标识：除名字以外的字段留空 */
int oih_serial_list(oih_serial_port_fn fn, void *user)
{
    DIR *d = opendir("/dev");
    struct dirent *e;
    int count = 0;

    if (!d) {
        return OIH_ERR;
    }
    while ((e = readdir(d)) != NULL) {
        oih_serial_port_t port;
        bool known = false;
        size_t i;

        for (i = 0; i < sizeof(k_dev_prefixes) / sizeof(k_dev_prefixes[0]) && !known; i++) {
            known = has_prefix(e->d_name, k_dev_prefixes[i]);
        }
        if (!known || (DEV_SKIP_DOTTED && strchr(e->d_name, '.') != NULL)) {
            continue;
        }
        memset(&port, 0, sizeof(port));
        snprintf(port.name, sizeof(port.name), "/dev/%s", e->d_name);
        fn(&port, user);
        count++;
    }
    closedir(d);
    return count;
}

#endif /* __linux__ */
