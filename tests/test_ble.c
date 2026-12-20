/*
 * 扩展能力 ble（PROTOCOL §6.6）的核心：用假的平台层（本文件实现 oih_pal.h 的蓝牙接口）驱动 oih_ble.c。
 * 帧与指令、连接号、服务树、找 CCCD 订阅、广播的合并与去重、错误代码、连接数上限、多条流共用扫描。
 *
 * 这个测试单独把 oih_ble.c 以 OIH_ENABLE_BLE=1 编进来；库里的网关不知道蓝牙，所以直接调 oih_ble_serve。
 */
#include "oih/oih_gateway.h"
#include "oih/oih_msg.h"
#include "oih_internal.h"
#include "test_common.h"

/* ---------------- 假的平台层 ----------------
 * 一台设备 AA:BB:CC:DD:EE:01（公共地址）：
 *   服务 0x180f，句柄 1..5：特征 0x2a19（声明 2，值 3，read|notify），CCCD 4，描述符 0x2904 在 5
 *   服务 4f494801-…，句柄 6..8：特征（声明 7，值 8，writeWithoutResponse|write），没有描述符
 * AA:BB:CC:DD:EE:02 连不上（超时）；AA:BB:CC:DD:EE:03 连上就断。 */

#define FAKE_MAX_CONN 2

static struct {
    oih_mutex_t *mx;
    oih_ble_handlers_t h;
    bool open;
    bool fail_open;
    bool fail_acquire;
    bool not_ready;
    int acquire_refs;
    int acquire_calls;
    int release_calls;
    bool scanning;
    bool active;
    int scan_calls;
    uint16_t next_handle;
    uint16_t conns[8];
    int n_conns;
    uint16_t last_write_handle;
    uint8_t last_write[16];
    size_t last_write_len;
    bool last_write_response;
    uint8_t last_connect_type;
    int last_connect_timeout;
} g_fake;

#define FAKE_MTU 185

static const uint8_t k_base[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                    0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb };

static void uuid16(uint8_t out[16], uint16_t v)
{
    memcpy(out, k_base, 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)v;
}

static bool fake_connected(uint16_t conn)
{
    int i;
    for (i = 0; i < g_fake.n_conns; i++) {
        if (g_fake.conns[i] == conn) {
            return true;
        }
    }
    return false;
}

static void fake_drop(uint16_t conn)
{
    int i;
    for (i = 0; i < g_fake.n_conns; i++) {
        if (g_fake.conns[i] == conn) {
            g_fake.conns[i] = g_fake.conns[--g_fake.n_conns];
            return;
        }
    }
}

int oih_ble_open(const oih_ble_handlers_t *h, oih_ble_info_t *info, char *err, size_t errcap)
{
    if (g_fake.fail_open || g_fake.open) {
        snprintf(err, errcap, "no controller");
        return OIH_ERR;
    }
    g_fake.h = *h;
    g_fake.open = true;
    g_fake.next_handle = 0x10;
    info->max_connections = FAKE_MAX_CONN;
    info->active_scan = true;
    info->raw = true;
    return OIH_OK;
}

void oih_ble_close(void)
{
    g_fake.open = false;
    g_fake.scanning = false;
    g_fake.n_conns = 0;
    g_fake.acquire_refs = 0;
}

int oih_ble_acquire(char *err, size_t errcap)
{
    oih_mutex_lock(g_fake.mx);
    if (g_fake.fail_acquire) {
        oih_mutex_unlock(g_fake.mx);
        snprintf(err, errcap, "acquire failed");
        return OIH_ERR;
    }
    g_fake.acquire_refs++;
    g_fake.acquire_calls++;
    oih_mutex_unlock(g_fake.mx);
    return OIH_OK;
}

void oih_ble_release(void)
{
    oih_mutex_lock(g_fake.mx);
    if (g_fake.acquire_refs > 0) {
        g_fake.acquire_refs--;
    }
    g_fake.release_calls++;
    oih_mutex_unlock(g_fake.mx);
}

bool oih_ble_ready(char *err, size_t errcap)
{
    if (g_fake.not_ready) {
        snprintf(err, errcap, "controller is off");
        return false;
    }
    return true;
}

int oih_ble_scan(bool enable, bool active, oih_ble_err_t *e)
{
    (void)e;
    oih_mutex_lock(g_fake.mx);
    g_fake.scanning = enable;
    g_fake.active = enable && active;
    g_fake.scan_calls++;
    oih_mutex_unlock(g_fake.mx);
    return OIH_BLE_OK;
}

int oih_ble_connect(const uint8_t addr[6], uint8_t addr_type, int timeout_ms, uint16_t *conn, uint16_t *mtu,
                    oih_ble_err_t *e)
{
    g_fake.last_connect_type = addr_type;
    g_fake.last_connect_timeout = timeout_ms;
    if (addr[5] == 0x02) {
        snprintf(e->message, sizeof(e->message), "no answer");
        return OIH_BLE_TIMEOUT;
    }
    oih_mutex_lock(g_fake.mx);
    *conn = g_fake.next_handle++;
    oih_mutex_unlock(g_fake.mx);
    *mtu = FAKE_MTU;
    if (addr[5] == 0x03) {
        g_fake.h.disconnected(*conn, 0x3e, g_fake.h.user); /* 连上就断：断开先于 connect 返回 */
        return OIH_BLE_OK;
    }
    oih_mutex_lock(g_fake.mx);
    g_fake.conns[g_fake.n_conns++] = *conn;
    oih_mutex_unlock(g_fake.mx);
    return OIH_BLE_OK;
}

int oih_ble_disconnect(uint16_t conn, oih_ble_err_t *e)
{
    bool was;
    (void)e;
    oih_mutex_lock(g_fake.mx);
    was = fake_connected(conn);
    fake_drop(conn);
    oih_mutex_unlock(g_fake.mx);
    if (!was) {
        return OIH_BLE_NOT_CONNECTED;
    }
    g_fake.h.disconnected(conn, 0x16, g_fake.h.user); /* 本机断开 */
    return OIH_BLE_OK;
}

int oih_ble_discover_services(uint16_t conn, oih_ble_service_t *out, int max, int *n, oih_ble_err_t *e)
{
    (void)e;
    if (!fake_connected(conn)) {
        return OIH_BLE_NOT_CONNECTED;
    }
    *n = 2;
    if (max >= 2) {
        out[0].start = 1;
        out[0].end = 5;
        uuid16(out[0].uuid, 0x180f);
        out[1].start = 6;
        out[1].end = 8;
        {
            static const uint8_t custom[16] = { 0x4f, 0x49, 0x48, 0x01, 0xb5, 0xa3, 0x4f, 0x91,
                                                0xa2, 0x59, 0x8e, 0x83, 0x89, 0xd1, 0x0c, 0x01 };
            memcpy(out[1].uuid, custom, 16);
        }
    }
    return OIH_BLE_OK;
}

int oih_ble_discover_characteristics(uint16_t conn, uint16_t start, uint16_t end, oih_ble_chr_t *out, int max, int *n,
                                     oih_ble_err_t *e)
{
    (void)end;
    (void)e;
    if (!fake_connected(conn)) {
        return OIH_BLE_NOT_CONNECTED;
    }
    *n = 1;
    if (max < 1) {
        return OIH_BLE_OK;
    }
    if (start == 1) {
        out[0].decl_handle = 2;
        out[0].value_handle = 3;
        out[0].properties = 0x12; /* read | notify */
        uuid16(out[0].uuid, 0x2a19);
    } else {
        out[0].decl_handle = 7;
        out[0].value_handle = 8;
        out[0].properties = 0x0c; /* writeWithoutResponse | write */
        uuid16(out[0].uuid, 0xfff1);
    }
    return OIH_BLE_OK;
}

int oih_ble_discover_descriptors(uint16_t conn, uint16_t value_handle, uint16_t end, oih_ble_dsc_t *out, int max,
                                 int *n, oih_ble_err_t *e)
{
    if (!fake_connected(conn)) {
        return OIH_BLE_NOT_CONNECTED;
    }
    /* 只有 0x2a19 的范围里有描述符；值 8 后面没有句柄，核心不应该来问 */
    CHECK(value_handle == 3 && end == 5);
    if (value_handle != 3) {
        e->att = 0x0a;
        return OIH_BLE_ATT;
    }
    *n = 2;
    if (max >= 2) {
        out[0].handle = 4;
        uuid16(out[0].uuid, 0x2902);
        out[1].handle = 5;
        uuid16(out[1].uuid, 0x2904);
    }
    return OIH_BLE_OK;
}

int oih_ble_read(uint16_t conn, uint16_t handle, uint8_t *buf, size_t cap, size_t *len, oih_ble_err_t *e)
{
    if (!fake_connected(conn)) {
        return OIH_BLE_NOT_CONNECTED;
    }
    if (handle != 3 || cap < 1) {
        e->att = 0x02; /* Read Not Permitted */
        snprintf(e->message, sizeof(e->message), "read not permitted");
        return OIH_BLE_ATT;
    }
    buf[0] = 0x64;
    *len = 1;
    return OIH_BLE_OK;
}

int oih_ble_write(uint16_t conn, uint16_t handle, const uint8_t *value, size_t len, bool response, oih_ble_err_t *e)
{
    if (!fake_connected(conn)) {
        return OIH_BLE_NOT_CONNECTED;
    }
    if (len > 512 || (!response && len > FAKE_MTU - 3)) {
        snprintf(e->message, sizeof(e->message), "too long");
        return OIH_BLE_INVALID;
    }
    oih_mutex_lock(g_fake.mx);
    g_fake.last_write_handle = handle;
    g_fake.last_write_len = len < sizeof(g_fake.last_write) ? len : sizeof(g_fake.last_write);
    memcpy(g_fake.last_write, value, g_fake.last_write_len);
    g_fake.last_write_response = response;
    oih_mutex_unlock(g_fake.mx);
    return OIH_BLE_OK;
}

/* 平台的蓝牙线程报上来一条广播 */
static void inject_adv_typed(uint8_t last, uint8_t addr_type, bool scan_rsp, const uint8_t *data, size_t len)
{
    oih_ble_adv_t a;
    memset(&a, 0, sizeof(a));
    a.addr[0] = 0xaa;
    a.addr[1] = 0xbb;
    a.addr[2] = 0xcc;
    a.addr[3] = 0xdd;
    a.addr[4] = 0xee;
    a.addr[5] = last;
    a.addr_type = addr_type;
    a.rssi = -60;
    a.connectable = true;
    a.scan_rsp = scan_rsp;
    a.data = data;
    a.len = len;
    g_fake.h.adv(&a, g_fake.h.user);
}

static void inject_adv(uint8_t last, bool scan_rsp, const uint8_t *data, size_t len)
{
    inject_adv_typed(last, OIH_BLE_ADDR_PUBLIC, scan_rsp, data, len);
}

/* write 指令：value 是 n 个 0x11 */
static char *write_cmd(int id, int n, bool response)
{
    char *s = (char *)malloc((size_t)n * 2 + 128);
    int k, off;

    REQUIRE(s != NULL);
    off = snprintf(s, 128, "{\"id\":%d,\"op\":\"write\",\"conn\":1,\"handle\":8,\"response\":%s,\"value\":\"", id,
                   response ? "true" : "false");
    for (k = 0; k < n; k++) {
        s[off++] = '1';
        s[off++] = '1';
    }
    memcpy(s + off, "\"}", 3);
    return s;
}

/* ---------------- 访问端一侧 ---------------- */

typedef struct {
    oih_gateway_t *gw;
    oih_ble_hub_t *hub;
    oih_stream_t *io;
    bool owned;
} job_t;

static void job_thread(void *p)
{
    job_t *j = (job_t *)p;
    oih_mem_resv_t resv;

    memset(&resv, 0, sizeof(resv));
    j->owned = oih_ble_serve(j->gw, j->hub, j->io, "", &resv);
    if (!j->owned) {
        oih_stream_destroy(j->io);
    }
}

static void send_raw(oih_stream_t *s, const char *json)
{
    uint8_t hdr[4];
    size_t n = strlen(json);
    oih_put_be32(hdr, (uint32_t)n);
    REQUIRE(s->write(s, hdr, 4) == 4);
    REQUIRE(s->write(s, json, n) == (int)n);
}

/* 读一帧并解析；流被关闭或超时返回 NULL */
static cJSON *read_frame(oih_stream_t *s, int timeout_ms)
{
    uint8_t hdr[4];
    uint32_t n;
    char *body;
    cJSON *j;

    if (oih_stream_read_full(s, hdr, 4, timeout_ms) != OIH_OK) {
        return NULL;
    }
    n = oih_get_be32(hdr);
    REQUIRE(n > 0 && n <= 65536);
    body = (char *)malloc(n + 1);
    REQUIRE(body != NULL);
    REQUIRE(oih_stream_read_full(s, body, n, timeout_ms) == OIH_OK);
    body[n] = '\0';
    j = cJSON_Parse(body);
    free(body);
    REQUIRE(cJSON_IsObject(j));
    return j;
}

static const char *str_of(const cJSON *j, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static double num_of(const cJSON *j, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
    return cJSON_IsNumber(v) ? v->valuedouble : -1;
}

/* 发一条指令，读回应答（指令之间没有别的事件时才这样用） */
static cJSON *call(oih_stream_t *s, const char *json, int id)
{
    cJSON *r;
    send_raw(s, json);
    r = read_frame(s, 5000);
    REQUIRE(r != NULL);
    CHECK(num_of(r, "id") == id);
    return r;
}

static void expect_ok(oih_stream_t *s, const char *json, int id)
{
    cJSON *r = call(s, json, id);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "ok")));
    cJSON_Delete(r);
}

static void expect_error(oih_stream_t *s, const char *json, int id, const char *code)
{
    cJSON *r = call(s, json, id);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "ok")));
    CHECK(strcmp(str_of(r, "error"), code) == 0);
    CHECK(str_of(r, "message")[0] != '\0');
    cJSON_Delete(r);
}

static oih_thread_t *start_stream(oih_gateway_t *gw, oih_ble_hub_t *hub, job_t *job, oih_stream_t **client)
{
    oih_stream_t *server;
    oih_thread_t *th;
    oih_msg_t resp;

    test_tcp_pair(client, &server);
    memset(job, 0, sizeof(*job));
    job->gw = gw;
    job->hub = hub;
    job->io = server;
    th = oih_thread_create(job_thread, job, 0);
    REQUIRE(th != NULL);
    REQUIRE(oih_msg_read(*client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_is(&resp, OIH_MT_JSON_RESPONSE));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "{}") == 0);
    oih_msg_free(&resp);
    return th;
}

static oih_ble_hub_t *new_hub(void)
{
    oih_ble_hub_t *hub;
    memset(&g_fake.h, 0, sizeof(g_fake.h));
    g_fake.scanning = g_fake.active = false;
    g_fake.scan_calls = 0;
    g_fake.n_conns = 0;
    hub = oih_ble_hub_new();
    REQUIRE(hub != NULL);
    return hub;
}

/* ---------------- 用例 ---------------- */

static void test_capability(void)
{
    oih_ble_hub_t *hub = new_hub();
    cJSON *cap = cJSON_CreateObject();

    oih_ble_add_capability(hub, cap);
    CHECK(num_of(cap, "connections") == FAKE_MAX_CONN);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cap, "active")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cap, "raw")));
    cJSON_Delete(cap);
    oih_ble_hub_free(hub);

    /* 没有控制器：不提供这项能力 */
    g_fake.fail_open = true;
    CHECK(oih_ble_hub_new() == NULL);
    g_fake.fail_open = false;
}

static void test_session(void)
{
    static const uint8_t adv[] = { 0x02, 0x01, 0x06 };
    static const uint8_t rsp[] = { 0x05, 0x09, 0x46, 0x61, 0x6b, 0x65 };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_ble_hub_t *hub = new_hub();
    oih_stream_t *client;
    oih_thread_t *th;
    uint16_t handle1;
    job_t job;
    cJSON *r, *svcs, *s0, *chr, *props, *dscs;

    REQUIRE(gw != NULL);
    th = start_stream(gw, hub, &job, &client);

    /* 扫描与广播 */
    expect_ok(client, "{\"id\":1,\"op\":\"scan\",\"active\":true}", 1);
    CHECK(g_fake.scanning && g_fake.active);
    inject_adv(0x01, false, adv, sizeof(adv));
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "event"), "adv") == 0);
    CHECK(strcmp(str_of(r, "address"), "AA:BB:CC:DD:EE:01") == 0);
    CHECK(strcmp(str_of(r, "addressType"), "public") == 0);
    CHECK(num_of(r, "rssi") == -60);
    CHECK(strcmp(str_of(r, "data"), "020106") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(r, "scanResponse") == NULL);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "connectable")));
    CHECK(cJSON_GetObjectItemCaseSensitive(r, "id") == NULL);
    cJSON_Delete(r);
    /* 1 秒内内容相同：丢掉。随后的扫描应答并上广播内容 */
    inject_adv(0x01, false, adv, sizeof(adv));
    inject_adv(0x01, true, rsp, sizeof(rsp));
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "data"), "020106") == 0);
    CHECK(strcmp(str_of(r, "scanResponse"), "050946616b65") == 0);
    cJSON_Delete(r);
    /* 值类型不对的字段按缺失处理：active 取缺省的 false；再改回主动 */
    expect_ok(client, "{\"id\":30,\"op\":\"scan\",\"active\":\"yes\"}", 30);
    CHECK(g_fake.scanning && !g_fake.active);
    expect_ok(client, "{\"id\":31,\"op\":\"scan\",\"active\":true}", 31);
    CHECK(g_fake.scanning && g_fake.active);

    /* 连接与服务发现 */
    r = call(client, "{\"id\":2,\"op\":\"connect\",\"address\":\"aa:bb:cc:dd:ee:01\",\"addressType\":\"public\"}", 2);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "ok")));
    CHECK(num_of(r, "conn") == 1);
    CHECK(num_of(r, "mtu") == 185);
    cJSON_Delete(r);
    handle1 = g_fake.conns[0];

    r = call(client, "{\"id\":3,\"op\":\"services\",\"conn\":1}", 3);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "ok")));
    svcs = cJSON_GetObjectItemCaseSensitive(r, "services");
    REQUIRE(cJSON_IsArray(svcs) && cJSON_GetArraySize(svcs) == 2);
    s0 = cJSON_GetArrayItem(svcs, 0);
    CHECK(strcmp(str_of(s0, "uuid"), "0000180f-0000-1000-8000-00805f9b34fb") == 0);
    CHECK(num_of(s0, "start") == 1 && num_of(s0, "end") == 5);
    chr = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s0, "characteristics"), 0);
    REQUIRE(chr != NULL);
    CHECK(strcmp(str_of(chr, "uuid"), "00002a19-0000-1000-8000-00805f9b34fb") == 0);
    CHECK(num_of(chr, "handle") == 3);
    props = cJSON_GetObjectItemCaseSensitive(chr, "properties");
    REQUIRE(cJSON_GetArraySize(props) == 2);
    CHECK(strcmp(cJSON_GetArrayItem(props, 0)->valuestring, "read") == 0);
    CHECK(strcmp(cJSON_GetArrayItem(props, 1)->valuestring, "notify") == 0);
    dscs = cJSON_GetObjectItemCaseSensitive(chr, "descriptors");
    REQUIRE(cJSON_GetArraySize(dscs) == 2);
    CHECK(strcmp(str_of(cJSON_GetArrayItem(dscs, 0), "uuid"), "00002902-0000-1000-8000-00805f9b34fb") == 0);
    CHECK(num_of(cJSON_GetArrayItem(dscs, 0), "handle") == 4);
    CHECK(strcmp(str_of(cJSON_GetArrayItem(svcs, 1), "uuid"), "4f494801-b5a3-4f91-a259-8e8389d10c01") == 0);
    chr = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(svcs, 1), "characteristics"), 0);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(chr, "descriptors")) == 0);
    cJSON_Delete(r);

    /* 读、写、订阅（网关写 CCCD）、通知 */
    r = call(client, "{\"id\":4,\"op\":\"read\",\"conn\":1,\"handle\":3}", 4);
    CHECK(strcmp(str_of(r, "value"), "64") == 0);
    cJSON_Delete(r);
    expect_ok(client, "{\"id\":5,\"op\":\"write\",\"conn\":1,\"handle\":8,\"value\":\"0A0b\",\"response\":false}", 5);
    CHECK(g_fake.last_write_handle == 8 && g_fake.last_write_len == 2 && !g_fake.last_write_response);
    CHECK(g_fake.last_write[0] == 0x0a && g_fake.last_write[1] == 0x0b);
    expect_ok(client, "{\"id\":6,\"op\":\"subscribe\",\"conn\":1,\"handle\":3,\"enable\":true}", 6);
    CHECK(g_fake.last_write_handle == 4 && g_fake.last_write_len == 2 && g_fake.last_write_response);
    CHECK(g_fake.last_write[0] == 0x01 && g_fake.last_write[1] == 0x00);
    /* indicate 只是偏好：0x2a19 只支持通知，照样写 0x0001 */
    expect_ok(client, "{\"id\":7,\"op\":\"subscribe\",\"conn\":1,\"handle\":3,\"enable\":true,\"indicate\":true}", 7);
    CHECK(g_fake.last_write[0] == 0x01 && g_fake.last_write[1] == 0x00);
    expect_ok(client, "{\"id\":32,\"op\":\"subscribe\",\"conn\":1,\"handle\":3,\"enable\":false}", 32);
    CHECK(g_fake.last_write[0] == 0x00 && g_fake.last_write[1] == 0x00);
    {
        static const uint8_t v[] = { 0x55, 0xaa };
        g_fake.h.notify(handle1, 3, v, sizeof(v), g_fake.h.user);
    }
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "event"), "notify") == 0);
    CHECK(num_of(r, "conn") == 1 && num_of(r, "handle") == 3);
    CHECK(strcmp(str_of(r, "value"), "55aa") == 0);
    cJSON_Delete(r);

    /* 错误代码 */
    r = call(client, "{\"id\":8,\"op\":\"read\",\"conn\":1,\"handle\":48}", 8);
    CHECK(strcmp(str_of(r, "error"), "gatt") == 0);
    CHECK(num_of(r, "att") == 2);
    cJSON_Delete(r);
    expect_error(client, "{\"id\":9,\"op\":\"read\",\"conn\":9,\"handle\":3}", 9, "not_connected");
    expect_error(client, "{\"id\":10,\"op\":\"frobnicate\"}", 10, "bad_request");
    expect_error(client, "{\"id\":11,\"op\":\"write\",\"conn\":1,\"handle\":8,\"value\":\"abc\"}", 11, "bad_request");
    /* 不可能是 ATT 句柄的整数：网关不知道的句柄，gatt + att 1；不是整数：bad_request */
    r = call(client, "{\"id\":12,\"op\":\"read\",\"conn\":1,\"handle\":0}", 12);
    CHECK(strcmp(str_of(r, "error"), "gatt") == 0 && num_of(r, "att") == 1);
    cJSON_Delete(r);
    r = call(client, "{\"id\":33,\"op\":\"write\",\"conn\":1,\"handle\":70000,\"value\":\"00\"}", 33);
    CHECK(strcmp(str_of(r, "error"), "gatt") == 0 && num_of(r, "att") == 1);
    cJSON_Delete(r);
    expect_error(client, "{\"id\":34,\"op\":\"read\",\"conn\":1,\"handle\":3.5}", 34, "bad_request");
    /* value 超过 512 字节，或 response:false 时超过 mtu - 3：bad_request */
    {
        char *s = write_cmd(35, 513, true);
        expect_error(client, s, 35, "bad_request");
        free(s);
        s = write_cmd(36, FAKE_MTU - 2, false);
        expect_error(client, s, 36, "bad_request");
        free(s);
        s = write_cmd(37, FAKE_MTU - 3, false);
        expect_ok(client, s, 37);
        free(s);
    }
    /* 特征既不支持通知也不支持指示（也没有 CCCD）：failed；不是特征值：bad_request */
    expect_error(client, "{\"id\":13,\"op\":\"subscribe\",\"conn\":1,\"handle\":8,\"enable\":true}", 13, "failed");
    expect_error(client, "{\"id\":14,\"op\":\"subscribe\",\"conn\":1,\"handle\":4,\"enable\":true}", 14, "bad_request");
    expect_error(client, "{\"id\":38,\"op\":\"subscribe\",\"conn\":1,\"handle\":0,\"enable\":true}", 38, "bad_request");
    expect_error(client, "{\"id\":15,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE\",\"addressType\":\"public\"}", 15,
                 "bad_request");
    /* 这条流已经连着同一地址（省略 addressType 也一样）：busy */
    expect_error(client, "{\"id\":16,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:01\"}", 16, "busy");
    expect_error(client, "{\"id\":39,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:01\",\"addressType\":\"random\"}",
                 39, "busy");
    expect_error(client, "{\"id\":40,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:09\",\"addressType\":\"other\"}",
                 40, "bad_request");
    /* 省略 addressType、又没见过这个地址的广播：failed，不去连 */
    expect_error(client, "{\"id\":41,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:0A\",\"timeout\":1234}", 41,
                 "failed");
    CHECK(g_fake.last_connect_timeout != 1234);
    expect_error(client,
                 "{\"id\":17,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:02\",\"addressType\":\"public\","
                 "\"timeout\":500}",
                 17, "timeout");
    CHECK(g_fake.last_connect_timeout == 500);
    expect_error(client,
                 "{\"id\":18,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:03\",\"addressType\":\"random\","
                 "\"timeout\":99999}",
                 18, "failed");
    CHECK(g_fake.last_connect_timeout == 30000 && g_fake.last_connect_type == OIH_BLE_ADDR_RANDOM);
    /* 没有 id、id 不是整数：仍然恰好一条应答，不带 id */
    send_raw(client, "{\"op\":\"scan\"}");
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(r, "id") == NULL);
    CHECK(strcmp(str_of(r, "error"), "bad_request") == 0);
    cJSON_Delete(r);
    send_raw(client, "{\"id\":1.5,\"op\":\"stopScan\"}");
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(r, "id") == NULL);
    CHECK(strcmp(str_of(r, "error"), "bad_request") == 0);
    cJSON_Delete(r);
    CHECK(g_fake.scanning); /* 那条 stopScan 没有执行 */

    /* 省略 addressType：用最近一次广播里的类型；timeout 小于等于 0 按 10000 */
    {
        static const uint8_t adv6[] = { 0x02, 0x01, 0x04 };
        inject_adv_typed(0x06, OIH_BLE_ADDR_RANDOM, false, adv6, sizeof(adv6));
    }
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "addressType"), "random") == 0);
    cJSON_Delete(r);
    r = call(client, "{\"id\":19,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:06\",\"timeout\":-5}", 19);
    CHECK(num_of(r, "conn") == 2);
    CHECK(g_fake.last_connect_type == OIH_BLE_ADDR_RANDOM && g_fake.last_connect_timeout == 10000);
    cJSON_Delete(r);
    /* 连接数上限（所有流合计） */
    expect_error(client, "{\"id\":20,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:07\",\"addressType\":\"public\"}",
                 20, "busy");
    /* 访问端自己 disconnect：只有应答，不发 disconnected。紧接着的指令的应答必须就是下一帧 */
    expect_ok(client, "{\"id\":21,\"op\":\"disconnect\",\"conn\":2}", 21);
    expect_error(client, "{\"id\":22,\"op\":\"disconnect\",\"conn\":2}", 22, "not_connected");

    /* 对端断开 */
    oih_mutex_lock(g_fake.mx);
    fake_drop(handle1);
    oih_mutex_unlock(g_fake.mx);
    g_fake.h.disconnected(handle1, 0x13, g_fake.h.user);
    r = read_frame(client, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "event"), "disconnected") == 0);
    CHECK(num_of(r, "conn") == 1 && num_of(r, "reason") == 0x13);
    cJSON_Delete(r);

    /* 再连一条，然后关流：网关停止扫描、断开这条流的连接 */
    r = call(client, "{\"id\":23,\"op\":\"connect\",\"address\":\"AA:BB:CC:DD:EE:01\",\"addressType\":\"public\"}", 23);
    CHECK(num_of(r, "conn") == 3);
    cJSON_Delete(r);
    oih_stream_destroy(client);
    oih_thread_join(th);
    CHECK(job.owned);
    CHECK(!g_fake.scanning);
    CHECK(g_fake.n_conns == 0);
    {
        oih_access_entry_t e;
        REQUIRE(oih_gateway_access_log(gw, &e, 1) == 1);
        CHECK(strcmp(e.type, OIH_ACCESS_SERVICE) == 0);
        CHECK(strcmp(e.target, "ble") == 0);
        CHECK(e.ok);
    }
    oih_ble_hub_free(hub);
    oih_gateway_free(gw);
}

/* N 为 0、超过 65536、帧不是 JSON 对象：关流 */
static void test_protocol_errors(void)
{
    static const char *const bad[] = { "zero", "huge", "[1,2]", "not json" };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_ble_hub_t *hub = new_hub();
    size_t i;

    REQUIRE(gw != NULL);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        oih_stream_t *client;
        job_t job;
        oih_thread_t *th = start_stream(gw, hub, &job, &client);
        uint8_t hdr[4], b;

        if (strcmp(bad[i], "zero") == 0) {
            oih_put_be32(hdr, 0);
            REQUIRE(client->write(client, hdr, 4) == 4);
        } else if (strcmp(bad[i], "huge") == 0) {
            oih_put_be32(hdr, 65537);
            REQUIRE(client->write(client, hdr, 4) == 4);
        } else {
            send_raw(client, bad[i]);
        }
        CHECK(oih_stream_read_full(client, &b, 1, 5000) != OIH_OK);
        oih_stream_destroy(client);
        oih_thread_join(th);
        CHECK(job.owned);
    }
    oih_ble_hub_free(hub);
    oih_gateway_free(gw);
}

/* 蓝牙此刻不可用、Config 不是 JSON 对象：Code 1，流交还调用者 */
static void test_refused(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_ble_hub_t *hub = new_hub();
    oih_stream_t *client, *server;
    oih_mem_resv_t resv;
    oih_msg_t resp;

    REQUIRE(gw != NULL);
    memset(&resv, 0, sizeof(resv));
    g_fake.not_ready = true;
    test_tcp_pair(&client, &server);
    CHECK(!oih_ble_serve(gw, hub, server, "", &resv));
    oih_stream_destroy(server);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "controller is off") == 0);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    g_fake.not_ready = false;
    CHECK(g_fake.acquire_refs == 0);

    g_fake.fail_acquire = true;
    test_tcp_pair(&client, &server);
    CHECK(!oih_ble_serve(gw, hub, server, "", &resv));
    oih_stream_destroy(server);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "acquire failed") == 0);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    g_fake.fail_acquire = false;
    CHECK(g_fake.acquire_refs == 0);

    test_tcp_pair(&client, &server);
    CHECK(!oih_ble_serve(gw, hub, server, "[]", &resv));
    oih_stream_destroy(server);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    oih_msg_free(&resp);
    oih_stream_destroy(client);

    /* 没有控制器的网关：同样 Code 1 */
    test_tcp_pair(&client, &server);
    CHECK(!oih_ble_serve(gw, NULL, server, "", &resv));
    oih_stream_destroy(server);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    oih_msg_free(&resp);
    oih_stream_destroy(client);

    oih_ble_hub_free(hub);
    oih_gateway_free(gw);
}

/* 两条流同时扫描：有一条要主动就主动扫描，广播两条都收到；都停了才停 */
static void test_two_streams(void)
{
    static const uint8_t adv[] = { 0x02, 0x01, 0x1a };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_ble_hub_t *hub = new_hub();
    oih_stream_t *a, *b;
    job_t ja, jb;
    oih_thread_t *ta, *tb;
    cJSON *r;

    REQUIRE(gw != NULL);
    ta = start_stream(gw, hub, &ja, &a);
    tb = start_stream(gw, hub, &jb, &b);
    expect_ok(a, "{\"id\":1,\"op\":\"scan\"}", 1);
    CHECK(g_fake.scanning && !g_fake.active);
    expect_ok(b, "{\"id\":1,\"op\":\"scan\",\"active\":true}", 1);
    CHECK(g_fake.scanning && g_fake.active);
    inject_adv(0x07, false, adv, sizeof(adv));
    r = read_frame(a, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "data"), "02011a") == 0);
    cJSON_Delete(r);
    r = read_frame(b, 5000);
    REQUIRE(r != NULL);
    CHECK(strcmp(str_of(r, "data"), "02011a") == 0);
    cJSON_Delete(r);
    expect_ok(b, "{\"id\":2,\"op\":\"stopScan\"}", 2);
    CHECK(g_fake.scanning && !g_fake.active);
    /* 关掉 a：没有流在扫描了 */
    oih_stream_destroy(a);
    oih_thread_join(ta);
    CHECK(!g_fake.scanning);
    oih_stream_destroy(b);
    oih_thread_join(tb);
    CHECK(g_fake.acquire_refs == 0);
    CHECK(g_fake.acquire_calls == g_fake.release_calls);
    oih_ble_hub_free(hub);
    oih_gateway_free(gw);
}

int main(void)
{
    test_init();
    g_fake.mx = oih_mutex_new();
    REQUIRE(g_fake.mx != NULL);
    RUN(test_capability);
    RUN(test_session);
    RUN(test_protocol_errors);
    RUN(test_refused);
    RUN(test_two_streams);
    oih_mutex_free(g_fake.mx);
    TEST_MAIN_END();
}
