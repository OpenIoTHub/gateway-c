/*
 * 虚拟网卡（Linux / Android 的 /dev/net/tun）：NewService 的 tap / tun 子服务。
 * 对应 gateway-go 的 netservice/services/connect/tapTun/tapTun_linux.go（OpenIoTHub/water）。
 *
 * 与 Go 版对齐的行为：
 *   - tap 与 tun 两种请求创建的都是 TAP 设备（Go 版的 NewTun 直接调用 NewTap），不带额外的包头
 *     （IFF_NO_PI），流与网卡之间不做任何封帧；
 *   - 接口名：Go 版请求的名字是 "OpenIoTHub-<unix 时间>"，超过内核 15 字符的上限，实际生效的是
 *     被截断后的 "OpenIoTHub-" 加时间的前 4 位——几年内不变，因而同一时刻只能存在一个。
 *     这里用 "OpenIoTHub-" 加 unix 时间的后 4 位（重名时顺延），前缀相同、可以并存；
 *   - 地址：等价于 `ip addr add 192.168.69.1/24 dev <名字>` 与 `ip link set dev <名字> up`，
 *     用 ioctl 直接完成，不依赖系统里有没有 ip 命令。
 * 需要 CAP_NET_ADMIN（通常即 root）。
 *
 * 状态：已做 musl（x86_64 / aarch64）与 Android NDK（arm64-v8a / armeabi-v7a）交叉编译验证，
 * 未运行验证（创建网卡需要 root 与 Linux 主机）。
 */
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "oih/oih_pal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <linux/if.h>
#include <linux/if_tun.h>

#define TUNTAP_POLL_SLICE_MS 200
#define TUNTAP_NAME_TRIES    16
#define TUNTAP_ADDR          "192.168.69.1"
#define TUNTAP_NETMASK       "255.255.255.0"

struct oih_tuntap {
    int fd;
    int closed; /* 原子访问 */
    char name[IFNAMSIZ];
};

static void set_err(char *err, size_t cap, const char *what)
{
    if (err && cap > 0) {
        snprintf(err, cap, "%s: %s", what, strerror(errno));
    }
}

/* 配置地址并把接口置为 UP。0 成功。 */
static int configure_interface(const char *name, char *err, size_t errcap)
{
    struct ifreq ifr;
    struct sockaddr_in sin;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

    if (s < 0) {
        set_err(err, errcap, "socket");
        return -1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;

    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    inet_pton(AF_INET, TUNTAP_ADDR, &sin.sin_addr);
    memcpy(&ifr.ifr_addr, &sin, sizeof(sin));
    if (ioctl(s, SIOCSIFADDR, &ifr) != 0) {
        set_err(err, errcap, "set address " TUNTAP_ADDR);
        close(s);
        return -1;
    }
    inet_pton(AF_INET, TUNTAP_NETMASK, &sin.sin_addr);
    memcpy(&ifr.ifr_netmask, &sin, sizeof(sin));
    if (ioctl(s, SIOCSIFNETMASK, &ifr) != 0) {
        set_err(err, errcap, "set netmask " TUNTAP_NETMASK);
        close(s);
        return -1;
    }
    if (ioctl(s, SIOCGIFFLAGS, &ifr) != 0) {
        set_err(err, errcap, "get interface flags");
        close(s);
        return -1;
    }
    ifr.ifr_flags = (short)(ifr.ifr_flags | IFF_UP | IFF_RUNNING);
    if (ioctl(s, SIOCSIFFLAGS, &ifr) != 0) {
        set_err(err, errcap, "set interface up");
        close(s);
        return -1;
    }
    close(s);
    return 0;
}

oih_tuntap_t *oih_tuntap_open(char *err, size_t errcap)
{
    oih_tuntap_t *t;
    struct ifreq ifr;
    unsigned suffix = (unsigned)((unsigned long)time(NULL) % 10000u);
    int fd, i, rc = -1;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) {
        fd = open("/dev/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC); /* Android 上的设备节点 */
    }
    if (fd < 0) {
        set_err(err, errcap, "open /dev/net/tun");
        return NULL;
    }
    for (i = 0; i < TUNTAP_NAME_TRIES && rc != 0; i++) {
        memset(&ifr, 0, sizeof(ifr));
        ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
        snprintf(ifr.ifr_name, IFNAMSIZ, "OpenIoTHub-%04u", (suffix + (unsigned)i) % 10000u);
        rc = ioctl(fd, TUNSETIFF, &ifr);
        if (rc != 0 && errno != EBUSY && errno != EEXIST) {
            break; /* 不是重名：权限不足等 */
        }
    }
    if (rc != 0) {
        set_err(err, errcap, "create tap device (TUNSETIFF)");
        close(fd);
        return NULL;
    }
    ifr.ifr_name[IFNAMSIZ - 1] = '\0';
    if (configure_interface(ifr.ifr_name, err, errcap) != 0) {
        close(fd); /* 非持久设备：关闭描述符即销毁 */
        return NULL;
    }
    t = (oih_tuntap_t *)calloc(1, sizeof(*t));
    if (!t) {
        close(fd);
        return NULL;
    }
    t->fd = fd;
    memcpy(t->name, ifr.ifr_name, IFNAMSIZ);
    return t;
}

static int tuntap_wait(oih_tuntap_t *t, short events, int timeout_ms)
{
    struct timespec ts;
    uint64_t deadline = 0, now;

    if (timeout_ms >= 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        deadline = (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000) + (uint64_t)timeout_ms;
    }
    for (;;) {
        struct pollfd pfd;
        int slice = TUNTAP_POLL_SLICE_MS, pr;

        if (__atomic_load_n(&t->closed, __ATOMIC_ACQUIRE)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            clock_gettime(CLOCK_MONOTONIC, &ts);
            now = (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            if (deadline - now < (uint64_t)slice) {
                slice = (int)(deadline - now);
            }
        }
        pfd.fd = t->fd;
        pfd.events = events;
        pfd.revents = 0;
        pr = poll(&pfd, 1, slice);
        if (pr < 0 && errno != EINTR) {
            return OIH_ERR;
        }
        if (pr > 0) {
            return (pfd.revents & POLLNVAL) ? OIH_ERR : OIH_OK;
        }
    }
}

int oih_tuntap_read(oih_tuntap_t *t, void *buf, size_t len, int timeout_ms)
{
    for (;;) {
        ssize_t n;
        int rc = tuntap_wait(t, POLLIN, timeout_ms);
        if (rc != OIH_OK) {
            return rc;
        }
        n = read(t->fd, buf, len); /* 每次读到一个完整的以太网帧 */
        if (n > 0) {
            return (int)n;
        }
        if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
            return OIH_ERR;
        }
    }
}

int oih_tuntap_write(oih_tuntap_t *t, const void *buf, size_t len)
{
    for (;;) {
        ssize_t n = write(t->fd, buf, len); /* 一次写入作为一个帧交给内核 */
        if (n >= 0) {
            return (int)len;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (tuntap_wait(t, POLLOUT, -1) != OIH_OK) {
                return OIH_ERR;
            }
            continue;
        }
        if (errno == EINVAL || errno == EIO) {
            return (int)len; /* 内核拒收的畸形帧（太短等）：丢弃，不结束整条流 */
        }
        return OIH_ERR;
    }
}

void oih_tuntap_shutdown(oih_tuntap_t *t)
{
    __atomic_store_n(&t->closed, 1, __ATOMIC_RELEASE);
}

void oih_tuntap_close(oih_tuntap_t *t)
{
    if (t) {
        close(t->fd);
        free(t);
    }
}
