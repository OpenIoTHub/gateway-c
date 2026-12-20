/*
 * 蓝牙低功耗（oih_pal.h"蓝牙低功耗"一节）的 ESP32 实现：NimBLE 主机，角色是中心设备与观察者。
 *
 * 与蓝牙配网的关系：配网（main/prov_ble.c）只在配网模式里初始化 NimBLE，配网模式不启动网关核心，
 * 收下凭据就重启（provisioning_run 不返回）。正常联网时 prov_ble_release_unused() 不再释放 BLE 控制器，
 * 由这里在网关创建时初始化 NimBLE。两者用同一份 NimBLE 配置（外围 + 中心 + 观察者），同一次开机里只有一方。
 *
 * 线程：本文件的函数在核心的处理线程里调用，阻塞等 NimBLE 主机任务里的回调。
 *   - 同一时刻只建立一条连接（s_conn_mx）；NimBLE 在扫描中不能发起连接，连接期间暂停扫描，连完按需恢复。
 *   - GATT 操作各自带一个等待对象。它和回调各持一份引用：等到时限还没回调时调用者先走，回调晚到也不会写坏内存。
 *     NimBLE 的 GATT 过程本身有 30 秒超时，连接断开时所有过程都以 ENOTCONN 结束，所以回调总会来。
 *   - 回调里只拿 portMUX 自旋锁，不拿 FreeRTOS 互斥量，不调核心以外的阻塞函数。
 *
 * 关闭 CONFIG_OIH_BLE 时本文件为空（核心不定义 OIH_ENABLE_BLE，不会调用这些函数）。
 */
#include "sdkconfig.h"

#if CONFIG_OIH_BLE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"

#include "oih/oih_pal.h"
#include "pal_esp.h"

static const char *TAG = "ble";

#define SYNC_WAIT_MS       5000
#define GATT_WAIT_MS       40000 /* NimBLE 的 GATT 过程 30 秒超时，再留一点余量 */
#define DISCONNECT_WAIT_MS 10000
#define CONNECT_SLACK_MS   5000
#define DEFAULT_MTU        23
#define VALUE_MAX          512
#define MAX_WAITERS        8

/* 一次等待：GATT 过程、MTU 交换或断开。结果放在对象自己的 data 里，调用者等到之后再拷走 */
typedef struct {
    SemaphoreHandle_t done;
    StaticSemaphore_t done_buf;
    int refs;   /* 受 s_lock 保护 */
    int status; /* NimBLE 返回码；0 成功 */
    uint16_t conn;
    uint16_t mtu;
    int n;      /* 发现到的项数（可能大于 max） */
    int max;
    size_t len; /* 读到的字节数 */
    size_t cap;
    bool finished;
    uint8_t data[]; /* 发现的结果数组，或读到的值 */
} op_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static oih_ble_handlers_t s_h;
static bool s_registered;
static bool s_open;
static int s_users;
static volatile bool s_synced;
static uint8_t s_own_addr_type;
static SemaphoreHandle_t s_lifecycle_mx; /* 保护按需启停（open/acquire/release/close） */
static StaticSemaphore_t s_lifecycle_mx_buf;
static SemaphoreHandle_t s_sync_sem;
static StaticSemaphore_t s_sync_sem_buf;
static SemaphoreHandle_t s_host_done_sem;
static StaticSemaphore_t s_host_done_sem_buf;
static SemaphoreHandle_t s_gap_mx; /* 扫描状态 */
static StaticSemaphore_t s_gap_mx_buf;
static SemaphoreHandle_t s_conn_mx; /* 一次一条连接 */
static StaticSemaphore_t s_conn_mx_buf;

/* 扫描：核心要的方式，与 NimBLE 此刻的状态。受 s_gap_mx 保护（s_scanning 另由 s_lock 保护，回调会改它） */
static bool s_scan_want;
static bool s_scan_active;
static bool s_scanning;
static bool s_scanning_active;
static bool s_connecting;

/* 正在建立的那条连接：BLE_GAP_EVENT_CONNECT 交给它 */
static op_t *s_conn_op;
/* 等断开完成的 disconnect 调用 */
static op_t *s_disc_waiters[MAX_WAITERS];

/* ---------------- 小工具 ---------------- */

static op_t *op_new(size_t extra)
{
    op_t *op = (op_t *)calloc(1, sizeof(*op) + extra);
    if (!op) {
        return NULL;
    }
    op->done = xSemaphoreCreateBinaryStatic(&op->done_buf);
    op->refs = 2; /* 调用者一份，回调一份 */
    op->cap = extra;
    return op;
}

static void op_put(op_t *op)
{
    bool last;

    portENTER_CRITICAL(&s_lock);
    last = --op->refs == 0;
    portEXIT_CRITICAL(&s_lock);
    if (last) {
        free(op);
    }
}

/* 回调一侧：只结束一次 */
static void op_finish(op_t *op, int status)
{
    bool first;

    portENTER_CRITICAL(&s_lock);
    first = !op->finished;
    op->finished = true;
    if (first) {
        op->status = status;
    }
    portEXIT_CRITICAL(&s_lock);
    if (first) {
        xSemaphoreGive(op->done);
        op_put(op);
    }
}

/* 调用者一侧：等回调；超时返回 false（回调晚到时由它释放 op） */
static bool op_wait(op_t *op, int timeout_ms)
{
    return xSemaphoreTake(op->done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void set_msg(oih_ble_err_t *e, const char *fmt, int v)
{
    if (e) {
        snprintf(e->message, sizeof(e->message), fmt, v);
    }
}

/* NimBLE 返回码 → 平台层的结果 */
static int map_rc(int rc, oih_ble_err_t *e)
{
    if (rc == 0) {
        return OIH_BLE_OK;
    }
    if (rc > BLE_HS_ERR_ATT_BASE && rc < BLE_HS_ERR_ATT_BASE + 0x100) {
        if (e) {
            e->att = rc - BLE_HS_ERR_ATT_BASE;
        }
        set_msg(e, "ATT error 0x%02x", rc - BLE_HS_ERR_ATT_BASE);
        return OIH_BLE_ATT;
    }
    if (rc >= BLE_HS_ERR_HCI_BASE && rc < BLE_HS_ERR_HCI_BASE + 0x100) {
        set_msg(e, "HCI error 0x%02x", rc - BLE_HS_ERR_HCI_BASE);
        return OIH_BLE_FAILED;
    }
    switch (rc) {
    case BLE_HS_ETIMEOUT:
    case BLE_HS_ETIMEOUT_HCI:
        set_msg(e, "timed out (%d)", rc);
        return OIH_BLE_TIMEOUT;
    case BLE_HS_ENOTCONN:
        set_msg(e, "not connected (%d)", rc);
        return OIH_BLE_NOT_CONNECTED;
    case BLE_HS_EBUSY:
    case BLE_HS_EALREADY:
    case BLE_HS_ENOMEM:
    case BLE_HS_ENOMEM_EVT:
        set_msg(e, "the controller is busy (%d)", rc);
        return OIH_BLE_BUSY;
    default:
        set_msg(e, "NimBLE error %d", rc);
        return OIH_BLE_FAILED;
    }
}

/* NimBLE 的地址是小端（val[0] 是最后一个字节） */
static void addr_from_nimble(uint8_t out[6], const uint8_t val[6])
{
    int i;
    for (i = 0; i < 6; i++) {
        out[i] = val[5 - i];
    }
}

static const uint8_t k_base_uuid[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                         0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb };

static void uuid_to_128(const ble_uuid_any_t *u, uint8_t out[16])
{
    int i;

    switch (u->u.type) {
    case BLE_UUID_TYPE_16:
        memcpy(out, k_base_uuid, 16);
        out[2] = (uint8_t)(u->u16.value >> 8);
        out[3] = (uint8_t)u->u16.value;
        break;
    case BLE_UUID_TYPE_32:
        memcpy(out, k_base_uuid, 16);
        out[0] = (uint8_t)(u->u32.value >> 24);
        out[1] = (uint8_t)(u->u32.value >> 16);
        out[2] = (uint8_t)(u->u32.value >> 8);
        out[3] = (uint8_t)u->u32.value;
        break;
    default:
        for (i = 0; i < 16; i++) {
            out[i] = u->u128.value[15 - i];
        }
        break;
    }
}

/* ---------------- 扫描 ---------------- */

static void report_adv(const ble_addr_t *addr, int8_t rssi, bool connectable, bool scan_rsp, const uint8_t *data,
                       size_t len)
{
    oih_ble_adv_t a;

    if (!s_h.adv) {
        return;
    }
    memset(&a, 0, sizeof(a));
    addr_from_nimble(a.addr, addr->val);
    a.addr_type = (addr->type == BLE_ADDR_RANDOM || addr->type == BLE_ADDR_RANDOM_ID) ? OIH_BLE_ADDR_RANDOM
                                                                                     : OIH_BLE_ADDR_PUBLIC;
    a.rssi = rssi;
    a.connectable = connectable;
    a.scan_rsp = scan_rsp;
    a.data = data;
    a.len = len;
    s_h.adv(&a, s_h.user);
}

static int disc_cb(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        report_adv(&ev->disc.addr, ev->disc.rssi,
                   ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
                       ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND,
                   ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP, ev->disc.data, ev->disc.length_data);
        break;
#if CONFIG_BT_NIMBLE_EXT_ADV
    case BLE_GAP_EVENT_EXT_DISC:
        if (ev->ext_disc.props & BLE_HCI_ADV_LEGACY_MASK) {
            uint8_t t = ev->ext_disc.legacy_event_type;
            report_adv(&ev->ext_disc.addr, ev->ext_disc.rssi,
                       t == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || t == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND,
                       t == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP, ev->ext_disc.data, ev->ext_disc.length_data);
        } else {
            report_adv(&ev->ext_disc.addr, ev->ext_disc.rssi, (ev->ext_disc.props & BLE_HCI_ADV_CONN_MASK) != 0,
                       (ev->ext_disc.props & BLE_HCI_ADV_SCAN_RSP_MASK) != 0, ev->ext_disc.data,
                       ev->ext_disc.length_data);
        }
        break;
#endif
    case BLE_GAP_EVENT_DISC_COMPLETE:
        /* 扫描被协议栈结束（复位等）：下一次 scan / connect 时按需重开 */
        portENTER_CRITICAL(&s_lock);
        s_scanning = false;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "扫描被协议栈结束（原因 %d）", ev->disc_complete.reason);
        break;
    default:
        break;
    }
    return 0;
}

/* 0.625 ms 为单位 */
static uint16_t scan_units(int ms)
{
    int v = ms * 8 / 5;
    return (uint16_t)(v < 4 ? 4 : v > 0x4000 ? 0x4000 : v);
}

/* 让 NimBLE 的扫描状态符合 s_scan_want / s_scan_active。调用者持有 s_gap_mx */
static int apply_scan_locked(oih_ble_err_t *e)
{
    struct ble_gap_disc_params p;
    bool scanning;
    int rc;

    portENTER_CRITICAL(&s_lock);
    scanning = s_scanning;
    portEXIT_CRITICAL(&s_lock);
    if (scanning && (!s_scan_want || s_connecting || s_scanning_active != s_scan_active)) {
        rc = ble_gap_disc_cancel();
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            return map_rc(rc, e);
        }
        portENTER_CRITICAL(&s_lock);
        s_scanning = false;
        portEXIT_CRITICAL(&s_lock);
        scanning = false;
    }
    if (scanning || !s_scan_want || s_connecting || !s_synced) {
        return OIH_BLE_OK;
    }
    memset(&p, 0, sizeof(p));
    p.itvl = scan_units(CONFIG_OIH_BLE_SCAN_INTERVAL_MS);
    p.window = scan_units(CONFIG_OIH_BLE_SCAN_WINDOW_MS);
    if (p.window > p.itvl) {
        p.window = p.itvl;
    }
    p.passive = s_scan_active ? 0 : 1;
    p.filter_duplicates = 0; /* 重复的广播也要（RSSI 会变）；去重在核心里按内容做 */
    rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, disc_cb, NULL);
    if (rc != 0) {
        return map_rc(rc, e);
    }
    portENTER_CRITICAL(&s_lock);
    s_scanning = true;
    portEXIT_CRITICAL(&s_lock);
    s_scanning_active = s_scan_active;
    return OIH_BLE_OK;
}

int oih_ble_scan(bool enable, bool active, oih_ble_err_t *e)
{
    int rc;

    if (!s_open) {
        set_msg(e, "bluetooth is not open (%d)", 0);
        return OIH_BLE_FAILED;
    }
    xSemaphoreTake(s_gap_mx, portMAX_DELAY);
    s_scan_want = enable;
    s_scan_active = active;
    rc = apply_scan_locked(e); /* 正在连接时只记下来，连完再开 */
    xSemaphoreGive(s_gap_mx);
    return rc;
}

/* ---------------- 连接 ---------------- */

static uint8_t s_notify_buf[VALUE_MAX]; /* 只在主机任务里用 */

static void finish_disc_waiters(uint16_t conn, int reason)
{
    op_t *found[MAX_WAITERS];
    int i, n = 0;

    portENTER_CRITICAL(&s_lock);
    for (i = 0; i < MAX_WAITERS; i++) {
        if (s_disc_waiters[i] && s_disc_waiters[i]->conn == conn) {
            found[n++] = s_disc_waiters[i];
            s_disc_waiters[i] = NULL;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    for (i = 0; i < n; i++) {
        op_finish(found[i], reason);
    }
}

static int conn_cb(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT: {
        op_t *op;
        portENTER_CRITICAL(&s_lock);
        op = s_conn_op;
        s_conn_op = NULL;
        portEXIT_CRITICAL(&s_lock);
        if (op) {
            op->conn = ev->connect.conn_handle;
            op_finish(op, ev->connect.status);
        } else if (ev->connect.status == 0) {
            /* 没人在等（连接超时之后才连上）：不要这条连接 */
            ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
        int reason = ev->disconnect.reason;
        int hci = reason >= BLE_HS_ERR_HCI_BASE && reason < BLE_HS_ERR_HCI_BASE + 0x100 ? reason - BLE_HS_ERR_HCI_BASE
                                                                                         : 0;
        uint16_t conn = ev->disconnect.conn.conn_handle;
        /* 先告诉核心再放行 oih_ble_disconnect：断开事件要排在 disconnect 的应答前面 */
        if (s_h.disconnected) {
            s_h.disconnected(conn, hci, s_h.user);
        }
        finish_disc_waiters(conn, 0);
        break;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint16_t len = OS_MBUF_PKTLEN(ev->notify_rx.om);
        if (len > sizeof(s_notify_buf)) {
            len = sizeof(s_notify_buf);
        }
        if (os_mbuf_copydata(ev->notify_rx.om, 0, len, s_notify_buf) == 0 && s_h.notify) {
            s_h.notify(ev->notify_rx.conn_handle, ev->notify_rx.attr_handle, s_notify_buf, len, s_h.user);
        }
        break;
    }
    default:
        break; /* 连接参数更新等：接受缺省处理 */
    }
    return 0;
}

static int mtu_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg)
{
    op_t *op = (op_t *)arg;
    (void)conn;
    op->mtu = mtu;
    op_finish(op, err->status);
    return 0;
}

int oih_ble_connect(const uint8_t addr[6], uint8_t addr_type, int timeout_ms, uint16_t *conn, uint16_t *mtu,
                    oih_ble_err_t *e)
{
    ble_addr_t peer;
    op_t *op = NULL, *mop = NULL;
    int i, rc, result = OIH_BLE_FAILED, status;

    if (!s_open || !s_synced) {
        set_msg(e, "bluetooth is not ready (%d)", 0);
        return OIH_BLE_FAILED;
    }
    memset(&peer, 0, sizeof(peer));
    peer.type = addr_type == OIH_BLE_ADDR_RANDOM ? BLE_ADDR_RANDOM : BLE_ADDR_PUBLIC;
    for (i = 0; i < 6; i++) {
        peer.val[i] = addr[5 - i];
    }
    *mtu = DEFAULT_MTU;

    xSemaphoreTake(s_conn_mx, portMAX_DELAY);
    xSemaphoreTake(s_gap_mx, portMAX_DELAY);
    s_connecting = true;
    rc = apply_scan_locked(NULL); /* 暂停扫描 */
    xSemaphoreGive(s_gap_mx);
    (void)rc;

    op = op_new(0);
    if (!op) {
        set_msg(e, "out of memory (%d)", 0);
        goto out;
    }
    portENTER_CRITICAL(&s_lock);
    s_conn_op = op;
    portEXIT_CRITICAL(&s_lock);
    rc = ble_gap_connect(s_own_addr_type, &peer, timeout_ms, NULL, conn_cb, NULL);
    if (rc != 0) {
        portENTER_CRITICAL(&s_lock);
        s_conn_op = NULL;
        portEXIT_CRITICAL(&s_lock);
        op_put(op); /* 回调那一份 */
        result = map_rc(rc, e);
        if (rc == BLE_HS_EDONE) {
            set_msg(e, "already connected to this device (%d)", rc);
            result = OIH_BLE_BUSY;
        }
        goto out;
    }
    if (!op_wait(op, timeout_ms + CONNECT_SLACK_MS)) {
        /* 协议栈的超时应该先到。没到就取消，取消也会带来一次 CONNECT 事件 */
        ble_gap_conn_cancel();
        if (!op_wait(op, 2000)) {
            portENTER_CRITICAL(&s_lock);
            if (s_conn_op == op) {
                s_conn_op = NULL;
                op->refs--; /* 回调不会再来 */
            }
            portEXIT_CRITICAL(&s_lock);
            set_msg(e, "connect did not finish (%d)", timeout_ms);
            result = OIH_BLE_TIMEOUT;
            goto out;
        }
    }
    status = op->status;
    if (status != 0) {
        result = map_rc(status, e);
        if (status == BLE_HS_EAPP || status == BLE_HS_ETIMEOUT) {
            set_msg(e, "no answer within %d ms", timeout_ms);
            result = OIH_BLE_TIMEOUT;
        }
        goto out;
    }
    *conn = op->conn;

    /* MTU：交换失败不算连接失败，按缺省的 23 用 */
    mop = op_new(0);
    if (mop) {
        rc = ble_gattc_exchange_mtu(*conn, mtu_cb, mop);
        if (rc != 0) {
            op_put(mop);
        } else if (op_wait(mop, GATT_WAIT_MS) && mop->status == BLE_HS_ENOTCONN) {
            set_msg(e, "the device disconnected during the MTU exchange (%d)", 0);
            result = OIH_BLE_NOT_CONNECTED;
            goto out;
        }
    }
    {
        uint16_t m = ble_att_mtu(*conn);
        *mtu = m ? m : DEFAULT_MTU;
    }
    result = OIH_BLE_OK;
out:
    if (op) {
        op_put(op);
    }
    if (mop) {
        op_put(mop);
    }
    xSemaphoreTake(s_gap_mx, portMAX_DELAY);
    s_connecting = false;
    apply_scan_locked(NULL); /* 恢复扫描 */
    xSemaphoreGive(s_gap_mx);
    xSemaphoreGive(s_conn_mx);
    return result;
}

int oih_ble_disconnect(uint16_t conn, oih_ble_err_t *e)
{
    struct ble_gap_conn_desc desc;
    op_t *op;
    int i, rc, slot = -1;

    if (ble_gap_conn_find(conn, &desc) != 0) {
        return OIH_BLE_NOT_CONNECTED;
    }
    op = op_new(0);
    if (!op) {
        set_msg(e, "out of memory (%d)", 0);
        return OIH_BLE_FAILED;
    }
    op->conn = conn;
    portENTER_CRITICAL(&s_lock);
    for (i = 0; i < MAX_WAITERS; i++) {
        if (!s_disc_waiters[i]) {
            s_disc_waiters[i] = op;
            slot = i;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (slot < 0) {
        op->refs = 1;
        op_put(op);
        set_msg(e, "too many disconnects at once (%d)", MAX_WAITERS);
        return OIH_BLE_BUSY;
    }
    rc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    if (rc != 0) {
        bool mine = false;
        portENTER_CRITICAL(&s_lock);
        if (s_disc_waiters[slot] == op) {
            s_disc_waiters[slot] = NULL;
            mine = true;
        }
        portEXIT_CRITICAL(&s_lock);
        if (mine) {
            op_put(op); /* 回调那一份 */
        } else {
            op_wait(op, DISCONNECT_WAIT_MS); /* 就在这时断开了 */
        }
        op_put(op);
        return rc == BLE_HS_ENOTCONN ? OIH_BLE_NOT_CONNECTED : map_rc(rc, e);
    }
    if (!op_wait(op, DISCONNECT_WAIT_MS)) {
        bool mine = false;
        portENTER_CRITICAL(&s_lock);
        if (s_disc_waiters[slot] == op) {
            s_disc_waiters[slot] = NULL;
            mine = true;
        }
        portEXIT_CRITICAL(&s_lock);
        if (mine) {
            op_put(op);
        }
        op_put(op);
        set_msg(e, "disconnect did not finish (%d)", DISCONNECT_WAIT_MS);
        return OIH_BLE_TIMEOUT;
    }
    op_put(op);
    return OIH_BLE_OK;
}

/* ---------------- 发现、读、写 ---------------- */

/* 发起了 GATT 过程之后等它结束；rc 是发起时的返回码（非 0 时回调不会来，这里替它放掉那一份引用）。
 * 不论结果如何，调用者自己的那一份引用都要 op_put */
static int gatt_wait(op_t *op, int rc, oih_ble_err_t *e)
{
    if (rc != 0) {
        op_put(op); /* 过程没开始，回调不会来 */
        return map_rc(rc, e);
    }
    if (!op_wait(op, GATT_WAIT_MS)) {
        set_msg(e, "GATT procedure did not finish (%d)", GATT_WAIT_MS);
        return OIH_BLE_TIMEOUT;
    }
    return map_rc(op->status, e);
}

static int svc_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    op_t *op = (op_t *)arg;
    (void)conn;
    if (err->status == 0 && svc) {
        if (op->n < op->max) {
            oih_ble_service_t *o = (oih_ble_service_t *)op->data + op->n;
            o->start = svc->start_handle;
            o->end = svc->end_handle;
            uuid_to_128(&svc->uuid, o->uuid);
        }
        op->n++;
        return 0;
    }
    op_finish(op, err->status == BLE_HS_EDONE ? 0 : err->status);
    return 0;
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg)
{
    op_t *op = (op_t *)arg;
    (void)conn;
    if (err->status == 0 && chr) {
        if (op->n < op->max) {
            oih_ble_chr_t *o = (oih_ble_chr_t *)op->data + op->n;
            o->decl_handle = chr->def_handle;
            o->value_handle = chr->val_handle;
            o->properties = chr->properties;
            uuid_to_128(&chr->uuid, o->uuid);
        }
        op->n++;
        return 0;
    }
    op_finish(op, err->status == BLE_HS_EDONE ? 0 : err->status);
    return 0;
}

static int dsc_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val_handle,
                  const struct ble_gatt_dsc *dsc, void *arg)
{
    op_t *op = (op_t *)arg;
    (void)conn;
    (void)chr_val_handle;
    if (err->status == 0 && dsc) {
        if (op->n < op->max) {
            oih_ble_dsc_t *o = (oih_ble_dsc_t *)op->data + op->n;
            o->handle = dsc->handle;
            uuid_to_128(&dsc->uuid, o->uuid);
        }
        op->n++;
        return 0;
    }
    op_finish(op, err->status == BLE_HS_EDONE ? 0 : err->status);
    return 0;
}

/* 发现的公共部分：item 是一项的大小 */
static int discover(int kind, uint16_t conn, uint16_t start, uint16_t end, void *out, size_t item, int max, int *n,
                    oih_ble_err_t *e)
{
    op_t *op = op_new(item * (size_t)(max > 0 ? max : 0));
    int rc, result;

    *n = 0;
    if (!op) {
        set_msg(e, "out of memory (%d)", 0);
        return OIH_BLE_FAILED;
    }
    op->max = max;
    if (kind == 0) {
        rc = ble_gattc_disc_all_svcs(conn, svc_cb, op);
    } else if (kind == 1) {
        rc = ble_gattc_disc_all_chrs(conn, start, end, chr_cb, op);
    } else {
        rc = ble_gattc_disc_all_dscs(conn, start, end, dsc_cb, op);
    }
    result = gatt_wait(op, rc, e);
    if (result == OIH_BLE_ATT && e && e->att == BLE_ATT_ERR_ATTR_NOT_FOUND) {
        result = OIH_BLE_OK; /* 找到头了 */
    }
    if (result == OIH_BLE_OK) {
        *n = op->n;
        memcpy(out, op->data, item * (size_t)(op->n < max ? op->n : max));
    }
    op_put(op);
    return result;
}

int oih_ble_discover_services(uint16_t conn, oih_ble_service_t *out, int max, int *n, oih_ble_err_t *e)
{
    return discover(0, conn, 0, 0, out, sizeof(*out), max, n, e);
}

int oih_ble_discover_characteristics(uint16_t conn, uint16_t start, uint16_t end, oih_ble_chr_t *out, int max, int *n,
                                     oih_ble_err_t *e)
{
    return discover(1, conn, start, end, out, sizeof(*out), max, n, e);
}

int oih_ble_discover_descriptors(uint16_t conn, uint16_t value_handle, uint16_t end, oih_ble_dsc_t *out, int max,
                                 int *n, oih_ble_err_t *e)
{
    return discover(2, conn, value_handle, end, out, sizeof(*out), max, n, e);
}

static int read_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    op_t *op = (op_t *)arg;
    (void)conn;
    if (err->status == 0 && attr) {
        uint16_t n = OS_MBUF_PKTLEN(attr->om);
        if (op->len + n > op->cap) {
            n = (uint16_t)(op->cap - op->len);
        }
        if (n > 0 && os_mbuf_copydata(attr->om, 0, n, op->data + op->len) == 0) {
            op->len += n;
        }
        return 0; /* 返回非 0 会让 NimBLE 悄悄结束过程、不再回调 */
    }
    /* 值的长度正好是 MTU - 1 的整数倍时，多出来的那次 Read Blob 可能被对端拒绝：已经读到的就是全部 */
    if (op->len > 0 && (err->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INVALID_OFFSET) ||
                        err->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_ATTR_NOT_LONG))) {
        op_finish(op, 0);
        return 0;
    }
    op_finish(op, err->status == BLE_HS_EDONE ? 0 : err->status);
    return 0;
}

int oih_ble_read(uint16_t conn, uint16_t handle, uint8_t *buf, size_t cap, size_t *len, oih_ble_err_t *e)
{
    op_t *op = op_new(cap < VALUE_MAX ? cap : VALUE_MAX);
    int rc, result;

    *len = 0;
    if (!op) {
        set_msg(e, "out of memory (%d)", 0);
        return OIH_BLE_FAILED;
    }
    rc = ble_gattc_read_long(conn, handle, 0, read_cb, op);
    result = gatt_wait(op, rc, e);
    if (result == OIH_BLE_OK) {
        memcpy(buf, op->data, op->len);
        *len = op->len;
    }
    op_put(op);
    return result;
}

static int write_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    (void)attr;
    op_finish((op_t *)arg, err->status);
    return 0;
}

int oih_ble_write(uint16_t conn, uint16_t handle, const uint8_t *value, size_t len, bool response, oih_ble_err_t *e)
{
    uint16_t mtu = ble_att_mtu(conn);
    op_t *op;
    int rc, result;

    if (mtu == 0) {
        return OIH_BLE_NOT_CONNECTED;
    }
    if (len > VALUE_MAX) {
        set_msg(e, "value longer than %d bytes", VALUE_MAX);
        return OIH_BLE_INVALID;
    }
    if (!response) {
        if (len > (size_t)(mtu - 3)) {
            set_msg(e, "write without response is limited to MTU - 3 = %d bytes", mtu - 3);
            return OIH_BLE_INVALID;
        }
        return map_rc(ble_gattc_write_no_rsp_flat(conn, handle, value, (uint16_t)len), e);
    }
    op = op_new(0);
    if (!op) {
        set_msg(e, "out of memory (%d)", 0);
        return OIH_BLE_FAILED;
    }
    if (len <= (size_t)(mtu - 3)) {
        rc = ble_gattc_write_flat(conn, handle, value, (uint16_t)len, write_cb, op);
    } else {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(value, (uint16_t)len);
        rc = om ? ble_gattc_write_long(conn, handle, 0, om, write_cb, op) : BLE_HS_ENOMEM; /* om 由它接管 */
    }
    result = gatt_wait(op, rc, e);
    op_put(op);
    return result;
}

/* ---------------- 打开 / 关闭 ---------------- */

static void on_reset(int reason)
{
    s_synced = false;
    portENTER_CRITICAL(&s_lock);
    s_scanning = false;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGE(TAG, "蓝牙主机复位，原因 %d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);

    if (rc == 0) {
        rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "蓝牙地址不可用：%d", rc);
        return;
    }
    s_synced = true;
    xSemaphoreGive(s_sync_sem);
    /* 复位之后重新同步：要是有流在扫描就接着扫（核心的线程正拿着锁时由它收尾） */
    if (s_open && xSemaphoreTake(s_gap_mx, 0) == pdTRUE) {
        apply_scan_locked(NULL);
        xSemaphoreGive(s_gap_mx);
    }
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    xSemaphoreGive(s_host_done_sem);
    nimble_port_freertos_deinit();
}

static void init_sync_primitives(void)
{
    if (!s_lifecycle_mx) {
        s_lifecycle_mx = xSemaphoreCreateMutexStatic(&s_lifecycle_mx_buf);
        s_sync_sem = xSemaphoreCreateBinaryStatic(&s_sync_sem_buf);
        s_host_done_sem = xSemaphoreCreateBinaryStatic(&s_host_done_sem_buf);
        s_gap_mx = xSemaphoreCreateMutexStatic(&s_gap_mx_buf);
        s_conn_mx = xSemaphoreCreateMutexStatic(&s_conn_mx_buf);
    }
}

/* 调用者持 s_lifecycle_mx。停止 NimBLE 主机任务并反初始化蓝牙控制器，将片内堆归还系统。 */
static void stop_nimble_locked(void)
{
    if (!s_open) {
        return;
    }
    xSemaphoreTake(s_gap_mx, portMAX_DELAY);
    s_scan_want = false;
    apply_scan_locked(NULL);
    xSemaphoreGive(s_gap_mx);
    s_open = false;
    s_synced = false;
    if (nimble_port_stop() == 0) {
        xSemaphoreTake(s_host_done_sem, pdMS_TO_TICKS(2000));
        vTaskDelay(pdMS_TO_TICKS(20));
        nimble_port_deinit();
    }
    portENTER_CRITICAL(&s_lock);
    s_scanning = false;
    s_scanning_active = false;
    s_connecting = false;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "NimBLE 已停止，释放蓝牙控制器与协议栈内存");
}

int oih_ble_open(const oih_ble_handlers_t *h, oih_ble_info_t *info, char *err, size_t errcap)
{
    init_sync_primitives();
    xSemaphoreTake(s_lifecycle_mx, portMAX_DELAY);
    if (s_registered) {
        xSemaphoreGive(s_lifecycle_mx);
        snprintf(err, errcap, "bluetooth is already open");
        return OIH_ERR;
    }
    s_h = *h;
    s_registered = true;
    s_users = 0;
    xSemaphoreGive(s_lifecycle_mx);

    info->max_connections = CONFIG_BT_NIMBLE_MAX_CONNECTIONS;
    info->active_scan = true;
    info->raw = true; /* NimBLE 报上来的就是 HCI 广播报告里的原始字节 */
    ESP_LOGI(TAG, "NimBLE 按需启用：最多 %d 个连接，扫描间隔 %d ms、窗口 %d ms（无 ble 流时不占蓝牙内存）",
             CONFIG_BT_NIMBLE_MAX_CONNECTIONS, CONFIG_OIH_BLE_SCAN_INTERVAL_MS, CONFIG_OIH_BLE_SCAN_WINDOW_MS);
    return OIH_OK;
}

static oih_esp_ble_prepare_fn s_mem_prepare;
static oih_esp_ble_done_fn s_mem_done;
static bool s_mem_held;

void oih_esp_ble_set_mem_hooks(oih_esp_ble_prepare_fn prepare, oih_esp_ble_done_fn done)
{
    s_mem_prepare = prepare;
    s_mem_done = done;
}

static void release_mem_hook_locked(void)
{
    if (s_mem_held) {
        s_mem_held = false;
        if (s_mem_done) {
            s_mem_done();
        }
    }
}

int oih_ble_acquire(char *err, size_t errcap)
{
    esp_err_t rc;

    init_sync_primitives();
    xSemaphoreTake(s_lifecycle_mx, portMAX_DELAY);
    if (!s_registered) {
        xSemaphoreGive(s_lifecycle_mx);
        snprintf(err, errcap, "bluetooth is not open");
        return OIH_ERR;
    }
    if (s_users > 0 && s_open) {
        s_users++;
        xSemaphoreGive(s_lifecycle_mx);
        return OIH_OK;
    }
    if (s_mem_prepare) {
        if (!s_mem_prepare()) {
            xSemaphoreGive(s_lifecycle_mx);
            snprintf(err, errcap, "insufficient internal memory to start bluetooth");
            return OIH_ERR;
        }
        s_mem_held = true;
    }
    xSemaphoreTake(s_sync_sem, 0);
    xSemaphoreTake(s_host_done_sem, 0);
    s_synced = false;
    rc = nimble_port_init();
    if (rc != ESP_OK) {
        release_mem_hook_locked();
        xSemaphoreGive(s_lifecycle_mx);
        snprintf(err, errcap, "NimBLE init failed: %s", esp_err_to_name(rc));
        return OIH_ERR;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    /* 不配对、不绑定、不保存密钥（§6.6） */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 0;
    s_open = true;
    nimble_port_freertos_init(host_task);
    if (xSemaphoreTake(s_sync_sem, pdMS_TO_TICKS(SYNC_WAIT_MS)) != pdTRUE) {
        snprintf(err, errcap, "the controller did not sync within %d ms", SYNC_WAIT_MS);
        stop_nimble_locked();
        release_mem_hook_locked();
        xSemaphoreGive(s_lifecycle_mx);
        return OIH_ERR;
    }
    s_users = 1;
    xSemaphoreGive(s_lifecycle_mx);
    ESP_LOGI(TAG, "NimBLE 就绪（按需启动）：最多 %d 个连接，扫描间隔 %d ms、窗口 %d ms",
             CONFIG_BT_NIMBLE_MAX_CONNECTIONS, CONFIG_OIH_BLE_SCAN_INTERVAL_MS, CONFIG_OIH_BLE_SCAN_WINDOW_MS);
    return OIH_OK;
}

void oih_ble_release(void)
{
    if (!s_lifecycle_mx) {
        return;
    }
    xSemaphoreTake(s_lifecycle_mx, portMAX_DELAY);
    if (s_users > 0) {
        s_users--;
        if (s_users == 0) {
            stop_nimble_locked();
            release_mem_hook_locked();
        }
    }
    xSemaphoreGive(s_lifecycle_mx);
}

void oih_ble_close(void)
{
    if (!s_lifecycle_mx) {
        return;
    }
    xSemaphoreTake(s_lifecycle_mx, portMAX_DELAY);
    stop_nimble_locked();
    release_mem_hook_locked();
    s_users = 0;
    s_registered = false;
    memset(&s_h, 0, sizeof(s_h));
    xSemaphoreGive(s_lifecycle_mx);
}

bool oih_ble_ready(char *err, size_t errcap)
{
    if (!s_open || !s_synced) {
        snprintf(err, errcap, "the bluetooth host is not synced with the controller");
        return false;
    }
    return true;
}

#endif /* CONFIG_OIH_BLE */
