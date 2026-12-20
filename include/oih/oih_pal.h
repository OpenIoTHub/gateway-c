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

/* 转发用的大块缓冲（yamux 接收环、会话读写缓冲、数据泵）。
 * 用 oih_pal_free_buffer 释放，大小必须与分配时相同。
 * 够大、且平台允许复用的块会进一个小池：下一次同样大小的分配直接拿走，不再走堆。
 * 向堆要不到时先把池里的块全部归还再要一次，所以池不会让分配失败。
 * 桌面与路由器上，堆分配等同 malloc。
 * ESP32 上大于片内阈值的块只从外置 PSRAM 分配：PSRAM 不够就返回 NULL，
 * 不退回片内（退回去会挤占 Wi-Fi 和线程栈）。没有外置内存时仍是 malloc，
 * 并且不进池，好让内存闸门马上看到归还的片内内存。 */
void *oih_pal_alloc_buffer(size_t size);
void oih_pal_free_buffer(void *p, size_t size);
/* 池里已有的、大小正好是 size 的字节数。下一次这样的分配不会再向堆要内存。没有则为 0。 */
size_t oih_pal_pooled_buffer(size_t size);

typedef struct {
    uint32_t hits;     /* 从池里拿走的次数 */
    uint32_t misses;   /* 向堆新要的次数 */
    uint32_t recycled; /* 放进池里的次数 */
    uint32_t released; /* 归还堆的次数 */
    size_t bytes;      /* 此刻留在池里的字节 */
} oih_buffer_pool_stats_t;

void oih_pal_buffer_pool_stats(oih_buffer_pool_stats_t *out);
void oih_pal_buffer_pool_stats_reset(void);
/* 把池里的块全部归还堆。 */
void oih_pal_buffer_pool_flush(void);

/* KCP 的段和发送缓冲。有外置 PSRAM 时放在那边：一段只有一千多字节，
 * 按普通 malloc 会落在片内，两条 P2P 会话的保底队列就能把片内预留占满。
 * 归还走缓冲池：段长按 256 字节取整，长度相近的段下次直接复用。ikcp 归还时不带长度，块头里记着。
 * PSRAM 不够时先腾空池，最后才退回片内；退回片内的段和没有 PSRAM 的 ESP32 上的段都马上归还片内。 */
bool oih_pal_queue_external(void);
size_t oih_pal_external_free(void);
/* 网关线程的栈是否在片外。是的话内存闸门不再把栈算进片内用量。
 * 初代 ESP32 的任务栈不能放片外（会碰到 Wi-Fi / ROM），那里始终返回 false。 */
bool oih_pal_thread_stack_external(void);
void *oih_pal_alloc_queue(size_t size);
void oih_pal_free_queue(void *p);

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

/* 169.254.0.0/16。只在产生它的那条链路上能用，不能当网关的转发目标。 */
static inline bool oih_addr_is_ipv4_link_local(const oih_addr_t *a)
{
    return a && a->family == OIH_AF_INET && a->ip[0] == 169 && a->ip[1] == 254;
}

/* 解析主机名或 IP 字面量。family 为 OIH_AF_UNSPEC 时不限。
 * 返回写入 out 的地址个数（0 表示失败）。 */
int oih_pal_resolve(const char *host, uint16_t port, int family, oih_addr_t *out, int max);

/* ---------------- 套接字 ---------------- */

typedef struct oih_sock oih_sock_t;

/* TCP 连接（带超时）。失败返回 NULL，并把原因写入 err（可为 NULL）。 */
oih_sock_t *oih_sock_tcp_connect(const oih_addr_t *addr, int timeout_ms, char *err, size_t errcap);
/* 绑定本地地址与端口（设 SO_REUSEADDR / SO_REUSEPORT）后再发起 TCP 连接，供 TCP 打洞使用。
 * bind_addr 为 NULL 时等同 oih_sock_tcp_connect。 */
oih_sock_t *oih_sock_tcp_connect_from(const oih_addr_t *bind_addr, const oih_addr_t *addr, int timeout_ms, char *err,
                                      size_t errcap);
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
/* 同上，失败时把原因（端口被占用、没有权限等）写入 err（可为 NULL）。 */
oih_sock_t *oih_sock_udp_open_err(int family, const oih_addr_t *bind, int flags, char *err, size_t errcap);
/* connect 到固定对端（之后 send/recv 即可）。 */
int oih_sock_udp_connect(oih_sock_t *s, const oih_addr_t *peer);
/* 加入组播组（默认接口）。 */
int oih_sock_udp_join_group(oih_sock_t *s, const oih_addr_t *group);

/* 流式：读到的字节数/0(EOF)；数据报：一个报文。 */
int oih_sock_recv(oih_sock_t *s, void *buf, size_t len, int timeout_ms);
/* 流式：写完 len 字节（stall_timeout_ms 内没有任何进展则失败，<=0 不限）；
 * 数据报：发送一个报文。成功返回 len。 */
int oih_sock_send(oih_sock_t *s, const void *buf, size_t len, int stall_timeout_ms);
/* 流式：把相邻的两段缓冲（如帧头 + 负载，或环形缓冲回绕的两段）拼在一起写出，
 * 避免额外的拷贝与小包。成功返回 hlen + dlen，失败返回 OIH_ERR。仅用于流式套接字。 */
int oih_sock_send2(oih_sock_t *s, const void *h, size_t hlen, const void *d, size_t dlen, int stall_timeout_ms);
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

/* 本进程还能再占多少个套接字。0 表示不设上限（桌面）。
 * ESP 上 lwIP 的套接字表很小，要给内置网页留出空位，所以这里是扣掉那部分之后的名额。 */
int oih_pal_socket_budget(void);
/* 给本线程接下来申请的套接字起个名字。名额用完而等待时，日志里会带上这个名字。
 * 不调用时按 TCP / UDP 和地址来写。桌面不设名额，调用无效果。 */
void oih_pal_socket_purpose(const char *why);
/* 为本线程预留 n 个名额，随后创建的套接字会用掉。名额不够时等到 timeout_ms。
 * budget 为 0 时立刻成功。成功返回 1。 */
int oih_pal_socket_prepare(int n, int timeout_ms);
/* 退回本线程还没用来创建套接字的预留。 */
void oih_pal_socket_cancel(int n);
/* 名额紧张：有线程在等名额，或者剩下的不到四分之一。这时空闲的转发要让出套接字。
 * budget 为 0 时恒为 false。 */
bool oih_pal_socket_scarce(void);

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

/* ---------------- 蓝牙低功耗（可选：扩展能力 ble，PROTOCOL §6.6） ---------------- */
/* 只有构建时定义了 OIH_ENABLE_BLE=1 核心才会调用本节的函数（oih_ble.c），否则不提供 ble 能力。
 * POSIX 与 Windows 平台不实现（Linux 的 BlueZ 由其他网关实现提供）。
 *
 * 核心只用到这几样：扫描、连接 / 断开、三种发现、读、写。帧、连接号、服务树、找 CCCD 订阅、
 * 广播的合并与去重、多条流共用控制器都在核心里。
 *
 * 线程：除 oih_ble_open / oih_ble_close 以外的函数都阻塞到操作结束，由核心在各条 ble 流的处理线程里调用，
 * 不同的流可能同时调用（同一时刻只能建立一条连接的平台在内部排队；扫描中不能发起连接的平台自己暂停、
 * 连完再恢复扫描）。阻塞中的调用不会被别的线程打断，所以每个操作都必须能自己结束（协议栈的超时、连接断开）。
 * 事件回调在平台的蓝牙线程里调用：必须很快返回，回调里不得调用本节的函数。 */

#define OIH_BLE_ADDR_PUBLIC 0
#define OIH_BLE_ADDR_RANDOM 1

/* 操作的结果 */
#define OIH_BLE_OK            0
#define OIH_BLE_FAILED        (-1)
#define OIH_BLE_TIMEOUT       (-2)
#define OIH_BLE_BUSY          (-3) /* 控制器正忙、连接数已满 */
#define OIH_BLE_NOT_CONNECTED (-4) /* 连接不存在或已断开 */
#define OIH_BLE_ATT           (-5) /* 对端回了 ATT 错误，错误码在 oih_ble_err_t 的 att */
#define OIH_BLE_INVALID       (-6) /* 请求本身不合法（例如超过 MTU - 3 的 Write Command），核心回 bad_request */

typedef struct {
    int att;          /* OIH_BLE_ATT 时的 ATT 错误码 */
    char message[96]; /* 给人看的原因（可以为空串） */
} oih_ble_err_t;

/* 一条广播报告。扫描应答单独报上来时 scan_rsp 为 true（核心把它并进这个地址最近的广播） */
typedef struct {
    uint8_t addr[6];   /* 书写顺序：addr[0] 是 "AA:BB:CC:DD:EE:FF" 里的 AA */
    uint8_t addr_type; /* OIH_BLE_ADDR_*（解析过的身份地址按它的类型报） */
    int8_t rssi;
    bool connectable;
    bool scan_rsp;
    const uint8_t *data; /* 只在回调期间有效 */
    size_t len;
} oih_ble_adv_t;

typedef struct {
    void (*adv)(const oih_ble_adv_t *adv, void *user);
    /* 通知与指示（指示的确认由平台回）。value 只在回调期间有效 */
    void (*notify)(uint16_t conn, uint16_t handle, const uint8_t *value, size_t len, void *user);
    /* 连接断开：对端断开、链路丢失，或 oih_ble_disconnect。reason 是 HCI 断开原因，不知道时为 0 */
    void (*disconnected)(uint16_t conn, int reason, void *user);
    void *user;
} oih_ble_handlers_t;

typedef struct {
    int max_connections; /* 同时能保持的 GATT 连接数；0 表示只能扫描 */
    bool active_scan;    /* 支持主动扫描 */
    bool raw;            /* adv 回调的 data 是空中收到的原始字节（能力参数 raw，§6.6） */
} oih_ble_info_t;

/* UUID 一律展开成 128 位（16 / 32 位的按蓝牙基础 UUID 展开），按书写顺序存放：
 * uuid[0] 是 "0000180f-0000-1000-8000-00805f9b34fb" 的第一个字节 0x00 */
typedef struct {
    uint16_t start, end;
    uint8_t uuid[16];
} oih_ble_service_t;

typedef struct {
    uint16_t decl_handle;  /* 特征声明 */
    uint16_t value_handle; /* 特征值 */
    uint8_t properties;    /* 特征声明里的属性位 */
    uint8_t uuid[16];
} oih_ble_chr_t;

typedef struct {
    uint16_t handle;
    uint8_t uuid[16];
} oih_ble_dsc_t;

/* 打开控制器并登记事件回调（h 被复制；回调一直有效到 oih_ble_close）。成功时填好 info 返回 OIH_OK；
 * 没有可用的控制器返回 OIH_ERR，原因写入 err。
 * 内存紧张的平台（ESP32）可在此时仅登记能力信息，推迟到第一条 ble 流调用 oih_ble_acquire 时再启动蓝牙协议栈，
 * 并在最后一条 ble 流调用 oih_ble_release 后停止释放，以节省空闲时的片内内存。 */
int oih_ble_open(const oih_ble_handlers_t *h, oih_ble_info_t *info, char *err, size_t errcap);
/* 停止扫描、断开全部连接、释放控制器；返回之后不再调用回调。 */
void oih_ble_close(void);
/* 进入一条 ble 流前调用（与 oih_ble_release 配对，可并发嵌套调用）。按需启停协议栈的平台在引用计数
 * 0→1 时初始化并等待控制器就绪；失败返回 OIH_ERR 并写入 err。常驻平台直接返回 OIH_OK。 */
int oih_ble_acquire(char *err, size_t errcap);
/* 一条 ble 流结束（已停扫并断开该流的连接）后调用；引用计数归零时按需停止并释放蓝牙协议栈内存。 */
void oih_ble_release(void);
/* 此刻能不能用（控制器被关掉、协议栈正在复位时为 false，原因写入 err）。 */
bool oih_ble_ready(char *err, size_t errcap);
/* enable 为 true 时开始扫描（已经在扫描就改成新的方式），为 false 时停止。广播经 adv 回调报上来，
 * 平台不做去重（重复的广播也要报，RSSI 会变）。 */
int oih_ble_scan(bool enable, bool active, oih_ble_err_t *e);
/* 建立连接并交换 MTU。timeout_ms 内连不上返回 OIH_BLE_TIMEOUT。成功时 *conn 是平台的连接句柄，
 * *mtu 是协商后的 ATT MTU（交换失败时为 23）。 */
int oih_ble_connect(const uint8_t addr[6], uint8_t addr_type, int timeout_ms, uint16_t *conn, uint16_t *mtu,
                    oih_ble_err_t *e);
/* 断开并等到断开完成；断开照常经 disconnected 回调报告（在本函数返回之前）。
 * 连接已经不在时返回 OIH_BLE_NOT_CONNECTED。 */
int oih_ble_disconnect(uint16_t conn, oih_ble_err_t *e);
/* 发现：结果写进 out（至多 max 项，按句柄从小到大），*n 是找到的总数（可能大于 max，多出的丢弃）。
 * 什么都没找到时返回 OIH_BLE_OK、*n 为 0。 */
int oih_ble_discover_services(uint16_t conn, oih_ble_service_t *out, int max, int *n, oih_ble_err_t *e);
int oih_ble_discover_characteristics(uint16_t conn, uint16_t start, uint16_t end, oih_ble_chr_t *out, int max, int *n,
                                     oih_ble_err_t *e);
/* 特征值句柄 value_handle 之后、到 end 为止（含）的描述符 */
int oih_ble_discover_descriptors(uint16_t conn, uint16_t value_handle, uint16_t end, oih_ble_dsc_t *out, int max,
                                 int *n, oih_ble_err_t *e);
/* 读完整的属性值（长属性分次读），最多 cap 字节，*len 是读到的长度。 */
int oih_ble_read(uint16_t conn, uint16_t handle, uint8_t *buf, size_t cap, size_t *len, oih_ble_err_t *e);
/* 写属性值。response 为 true 时等对端确认（超过 MTU - 3 时用长写）；为 false 时用 Write Command，
 * 超过此刻的 MTU - 3 时返回 OIH_BLE_INVALID。超过 512 字节同样返回 OIH_BLE_INVALID。 */
int oih_ble_write(uint16_t conn, uint16_t handle, const uint8_t *value, size_t len, bool response, oih_ble_err_t *e);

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
/* IPv4：在地址为 ifaddr 的接口上加入 / 退出组播组（oih_sock_udp_join_group 只加入默认接口）。 */
int oih_sock_udp_join_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr);
int oih_sock_udp_leave_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr);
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
