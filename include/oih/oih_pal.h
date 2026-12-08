/*
 * 平台抽象层（PAL）接口。
 *
 * src/core/ 只依赖 C99 标准库与本头文件声明的接口；所有系统调用（套接字、线程、
 * 时钟、随机数、休眠、系统信息）都经由 PAL。移植到新平台（ESP32/RTOS 等）只需实现
 * 本文件声明的函数，参考 src/platform/posix 与 src/platform/win32。
 *
 * 约定：
 *   - 所有句柄类型都是不透明指针，由 PAL 分配/释放；
 *   - 返回 int 的 I/O 函数：>0 为字节数，0 为对端有序关闭（仅流式），
 *     OIH_ERR 为错误/已关闭，OIH_TIMEOUT 为超时；
 *   - timeout_ms < 0 表示一直等待。等待中的调用必须能被 oih_sock_shutdown() 唤醒
 *     （实现上可用分片轮询，唤醒延迟应不超过几百毫秒）。
 */
#ifndef OIH_PAL_H
#define OIH_PAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_OK      0
#define OIH_ERR     (-1) /* 错误或连接已关闭 */
#define OIH_TIMEOUT (-2) /* 超时 */

/* ---------------- 初始化 ---------------- */

/* 进程级初始化（Winsock 启动、忽略 SIGPIPE 等），可重复调用。0 成功。 */
int oih_pal_init(void);

/* ---------------- 时钟 / 休眠 / 随机数 ---------------- */

uint64_t oih_pal_now_ms(void);   /* 单调时钟，毫秒 */
int64_t oih_pal_unix_time(void); /* 墙上时间，秒（未校时的设备可返回 0） */
void oih_pal_sleep_ms(uint32_t ms);
/* 填充密码学强度的随机字节；0 成功。 */
int oih_pal_random(void *buf, size_t len);

/* ---------------- 线程 ---------------- */

typedef struct oih_thread oih_thread_t;
typedef void (*oih_thread_fn)(void *arg);

/* stack_size 为 0 时使用平台默认值。创建失败返回 NULL / OIH_ERR（fn 不会被调用）。 */
oih_thread_t *oih_thread_create(oih_thread_fn fn, void *arg, size_t stack_size);
void oih_thread_join(oih_thread_t *t); /* 等待结束并释放句柄 */
int oih_thread_detached(oih_thread_fn fn, void *arg, size_t stack_size);

typedef struct oih_mutex oih_mutex_t;
oih_mutex_t *oih_mutex_new(void);
void oih_mutex_free(oih_mutex_t *m);
void oih_mutex_lock(oih_mutex_t *m);
bool oih_mutex_trylock(oih_mutex_t *m);
void oih_mutex_unlock(oih_mutex_t *m);

typedef struct oih_cond oih_cond_t;
oih_cond_t *oih_cond_new(void);
void oih_cond_free(oih_cond_t *c);
void oih_cond_wait(oih_cond_t *c, oih_mutex_t *m);
/* 相对超时；OIH_OK 被唤醒（含虚假唤醒），OIH_TIMEOUT 超时。 */
int oih_cond_timedwait(oih_cond_t *c, oih_mutex_t *m, uint32_t timeout_ms);
void oih_cond_signal(oih_cond_t *c);
void oih_cond_broadcast(oih_cond_t *c);

/* ---------------- 网络地址 ---------------- */

#define OIH_AF_UNSPEC 0
#define OIH_AF_INET   4
#define OIH_AF_INET6  6

typedef struct {
    uint8_t family;    /* OIH_AF_INET / OIH_AF_INET6 */
    uint8_t ip[16];    /* IPv4 用前 4 字节（网络序） */
    uint16_t port;     /* 主机序 */
    uint32_t scope_id; /* IPv6 链路本地地址的接口索引 */
} oih_addr_t;

/* 解析主机名或 IP 字面量。family 为 OIH_AF_UNSPEC 时不限。
 * 返回写入 out 的地址个数（0 表示失败）。 */
int oih_pal_resolve(const char *host, uint16_t port, int family, oih_addr_t *out, int max);

/* ---------------- 套接字 ---------------- */

typedef struct oih_sock oih_sock_t;

/* TCP 连接（带超时）。失败返回 NULL，并把原因写入 err（可为 NULL）。 */
oih_sock_t *oih_sock_tcp_connect(const oih_addr_t *addr, int timeout_ms, char *err, size_t errcap);
/* TCP 监听；bind 为 NULL 时监听所有地址（尽量双栈）。 */
oih_sock_t *oih_sock_tcp_listen(const oih_addr_t *bind, uint16_t port, int backlog);
oih_sock_t *oih_sock_tcp_accept(oih_sock_t *listener, int timeout_ms, oih_addr_t *peer);

#define OIH_UDP_REUSEADDR 0x1
#define OIH_UDP_V6ONLY    0x2 /* IPv6 套接字只收发 IPv6，不接收 IPv4 映射地址 */
#define OIH_UDP_BROADCAST 0x4 /* 允许向广播地址发送（mDNS 的定向广播查询） */
#define OIH_UDP_NOREUSEPORT 0x8 /* 只设 SO_REUSEADDR，不设 SO_REUSEPORT（浏览 5353 时用） */
#define OIH_UDP_MCAST_TTL1 0x10 /* IPv4 组播 TTL 设为 1（lwIP 默认是 UDP_TTL，会发出本网段） */
/* 打开 UDP 套接字并绑定。bind 为 NULL 时绑定 family 的任意地址与随机端口。 */
oih_sock_t *oih_sock_udp_open(int family, const oih_addr_t *bind, int flags);
/* connect 到固定对端（之后 send/recv 即可）。 */
int oih_sock_udp_connect(oih_sock_t *s, const oih_addr_t *peer);
/* 加入组播组（默认接口）。 */
int oih_sock_udp_join_group(oih_sock_t *s, const oih_addr_t *group);

/* 流式：读到的字节数/0(EOF)；数据报：一个报文。 */
int oih_sock_recv(oih_sock_t *s, void *buf, size_t len, int timeout_ms);
/* 流式：写完 len 字节（stall_timeout_ms 内没有任何进展则失败，<=0 不限）；
 * 数据报：发送一个报文。成功返回 len。 */
int oih_sock_send(oih_sock_t *s, const void *buf, size_t len, int stall_timeout_ms);
int oih_sock_recvfrom(oih_sock_t *s, void *buf, size_t len, oih_addr_t *from, int timeout_ms);
int oih_sock_sendto(oih_sock_t *s, const void *buf, size_t len, const oih_addr_t *to);
int oih_sock_local_addr(oih_sock_t *s, oih_addr_t *out);

/* 等待可读/可写（供 TLS 等非阻塞封装使用）。返回 OIH_OK / OIH_TIMEOUT / OIH_ERR。 */
int oih_sock_wait(oih_sock_t *s, bool want_read, bool want_write, int timeout_ms);
/* 原生描述符（POSIX fd / Winsock SOCKET），仅供平台相关模块（TLS）使用。 */
intptr_t oih_sock_native(oih_sock_t *s);

/* 关闭读写并唤醒所有阻塞在该套接字上的调用（幂等，不释放）。 */
void oih_sock_shutdown(oih_sock_t *s);
/* 释放套接字（调用前须保证没有其他线程仍在使用）。 */
void oih_sock_close(oih_sock_t *s);

/* ---------------- 系统信息（GetSystemStatus / GetGatewayInfo 子服务） ---------------- */

#define OIH_SYS_MAX_CPUS  64
#define OIH_SYS_MAX_IOS   4
#define OIH_SYS_MAX_DISKS 32

typedef struct {
    /* hosts */
    uint64_t uptime;    /* 秒 */
    uint64_t boot_time; /* unix 秒 */
    uint64_t procs;
    char hostname[64];         /* 主机名（GetGatewayInfo 用，GetSystemStatus 不输出） */
    char os[32];               /* linux / darwin / windows … */
    char platform[64];         /* 发行版或平台名 */
    char platform_version[64];
    char kernel_arch[32];
    char kernel_version[96];
    /* mems（字节） */
    uint64_t mem_total, mem_available, mem_used, mem_free;
    uint64_t mem_buffers, mem_shared, mem_cached;
    double mem_used_percent;
    /* cpus */
    int n_cpus;
    struct {
        int32_t cpu; /* 从 1 开始 */
        int32_t cores;
        char model[96];
    } cpus[OIH_SYS_MAX_CPUS];
    /* ios（网络收发计数） */
    int n_ios;
    struct {
        char name[32];
        uint64_t bytes_sent, bytes_recv, packets_sent, packets_recv;
    } ios[OIH_SYS_MAX_IOS];
    /* disks */
    int n_disks;
    struct {
        char mount[128];
        uint64_t total, free, used;
        double used_percent;
    } disks[OIH_SYS_MAX_DISKS];
} oih_sysinfo_t;

/* 取不到的字段保持 0/空串。0 成功。 */
int oih_pal_sysinfo(oih_sysinfo_t *out);

/* 与 Go 的 runtime.GOOS / runtime.GOARCH 同名的系统与架构标识。 */
const char *oih_pal_os(void);
const char *oih_pal_arch(void);

/* ---------------- 串口（可选） ---------------- */

typedef struct oih_serial oih_serial_t;

typedef struct {
    const char *port_name;
    uint32_t baud_rate;
    uint32_t data_bits; /* 5..8 */
    uint32_t stop_bits; /* 1 或 2 */
    int parity;         /* 0 无 / 1 奇 / 2 偶 */
    bool rtscts;
    uint32_t inter_char_timeout_ms; /* 0 不启用 */
    uint32_t min_read_size;
} oih_serial_opts_t;

/* 平台不支持时返回 NULL。 */
oih_serial_t *oih_serial_open(const oih_serial_opts_t *opts, char *err, size_t errcap);
int oih_serial_read(oih_serial_t *s, void *buf, size_t len, int timeout_ms);
int oih_serial_write(oih_serial_t *s, const void *buf, size_t len);
void oih_serial_shutdown(oih_serial_t *s); /* 唤醒阻塞的读写（幂等） */
void oih_serial_close(oih_serial_t *s);

/* 串口列表（NewService{serialList}，PROTOCOL §6.7）里的一项。取不到的字段为空串，字符串都是 UTF-8。 */
typedef struct {
    char name[64];            /* 原样交给 oih_serial_open 的 port_name 就能打开的名字 */
    char description[192];    /* USB 描述符里的字符串（产品名、厂商、序列号） */
    char manufacturer[192];
    char serial_number[192];
    char vid[5];              /* 4 位大写十六进制；不是 USB 设备或拿不到时为空串 */
    char pid[5];
} oih_serial_port_t;

typedef void (*oih_serial_port_fn)(const oih_serial_port_t *port, void *user);

/* 列出本机的串口：每找到一个就在调用者的线程里调用一次 fn，顺序不限。不打开串口，也不改变它的状态。
 * 返回找到的个数（可以是 0）；平台列不出来时返回 OIH_ERR。每个平台都要实现。 */
int oih_serial_list(oih_serial_port_fn fn, void *user);

/* ---------------- 网络接口（可选：仅 mDNS 响应器 oih_mdns_responder.c 使用） ---------------- */
/* 不编译 mDNS 响应器（OIH_ENABLE_MDNS_RESPONDER 未定义为 1）的平台不需要实现本节的函数。 */

typedef struct {
    uint32_t index;     /* 系统的接口索引（同一接口上的各个地址相同） */
    bool loopback;
    uint8_t prefix_len; /* 子网前缀长度（取不到时为 0） */
    oih_addr_t addr;    /* IPv4，或 IPv6（链路本地地址带 scope_id）；port 恒为 0 */
} oih_netif_addr_t;

/* 列出处于 UP 状态且支持组播的接口上的地址。返回写入 out 的条数（可能为 0），OIH_ERR 表示失败。 */
int oih_pal_netif_addrs(oih_netif_addr_t *out, int max);
/* 第一个非回环接口的硬件地址。OIH_OK 成功，取不到返回 OIH_ERR。 */
int oih_pal_mac_address(uint8_t mac[6]);
/* IPv4：在地址为 ifaddr 的接口上加入组播组（oih_sock_udp_join_group 只加入默认接口）。 */
int oih_sock_udp_join_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr);
/* IPv4：选择此后发送组播报文的出口接口（按接口地址）。 */
int oih_sock_udp_set_multicast_if(oih_sock_t *s, const oih_addr_t *ifaddr);

/* ---------------- 虚拟网卡（可选：tap / tun 子服务） ---------------- */
/* 只有构建时定义了 OIH_ENABLE_TUNTAP=1 核心才会调用本节的函数（否则 tap / tun 请求回 Unknown service type）。 */

typedef struct oih_tuntap oih_tuntap_t;

/* 创建一个 TAP 设备（二层，不带额外的包头），按 gateway-go 的约定命名并配置地址
 * 192.168.69.1/24、置为 UP。需要特权。失败或平台不支持时返回 NULL，原因写入 err。 */
oih_tuntap_t *oih_tuntap_open(char *err, size_t errcap);
/* 读一帧 / 写一帧，语义同 oih_sock_recv / oih_sock_send（数据报）。 */
int oih_tuntap_read(oih_tuntap_t *t, void *buf, size_t len, int timeout_ms);
int oih_tuntap_write(oih_tuntap_t *t, const void *buf, size_t len);
void oih_tuntap_shutdown(oih_tuntap_t *t); /* 唤醒阻塞的读写（幂等） */
void oih_tuntap_close(oih_tuntap_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OIH_PAL_H */
