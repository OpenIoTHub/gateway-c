/*
 * WebSocket 客户端单元测试：对着进程内的一个最小 WebSocket 服务端验证握手、掩码、
 * 文本/二进制帧选择、分片、16/64 位长度、Ping/Pong 与关闭。
 */
#include "oih/oih_net.h"
#include "test_common.h"

typedef struct {
    oih_sock_t *listener;
    oih_thread_t *thread;
    int mode; /* 0 正常；1 回 200 而不是 101；2 Accept 值错误 */
    /* 观察到的客户端行为 */
    char request[2048];
    int n_frames;
    int opcodes[16];
    size_t lengths[16];
    bool all_masked;
    bool got_pong;
    bool got_close;
} ws_server_t;

static int srv_read_full(oih_sock_t *c, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int n = oih_sock_recv(c, buf + got, len - got, 5000);
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

/* 发送一个不带掩码的服务端帧 */
static void srv_send_frame(oih_sock_t *c, int fin, int opcode, const uint8_t *payload, size_t len)
{
    uint8_t hdr[10];
    size_t hlen = 2;
    hdr[0] = (uint8_t)((fin ? 0x80 : 0) | opcode);
    if (len < 126) {
        hdr[1] = (uint8_t)len;
    } else if (len <= 0xFFFF) {
        hdr[1] = 126;
        oih_put_be16(hdr + 2, (uint16_t)len);
        hlen = 4;
    } else {
        hdr[1] = 127;
        oih_put_be32(hdr + 2, 0);
        oih_put_be32(hdr + 6, (uint32_t)len);
        hlen = 10;
    }
    oih_sock_send(c, hdr, hlen, 5000);
    if (len > 0) {
        oih_sock_send(c, payload, len, 5000);
    }
}

static void ws_server_thread(void *p)
{
    ws_server_t *s = (ws_server_t *)p;
    oih_sock_t *c = oih_sock_tcp_accept(s->listener, 5000, NULL);
    size_t got = 0;
    char *key, *eol, accept[64], resp[512];
    uint8_t *payload;
    int n;

    if (!c) {
        return;
    }
    /* 读握手请求 */
    while (got < sizeof(s->request) - 1) {
        n = oih_sock_recv(c, s->request + got, sizeof(s->request) - 1 - got, 5000);
        if (n <= 0) {
            goto done;
        }
        got += (size_t)n;
        s->request[got] = '\0';
        if (strstr(s->request, "\r\n\r\n")) {
            break;
        }
    }
    if (s->mode == 1) {
        const char *plain = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi";
        oih_sock_send(c, plain, strlen(plain), 5000);
        goto done;
    }
    key = strstr(s->request, "Sec-WebSocket-Key: ");
    if (!key) {
        goto done;
    }
    key += 19;
    eol = strstr(key, "\r\n");
    if (!eol) {
        goto done;
    }
    {
        char keybuf[64];
        size_t klen = (size_t)(eol - key);
        if (klen >= sizeof(keybuf)) {
            goto done;
        }
        memcpy(keybuf, key, klen);
        keybuf[klen] = '\0';
        oih_ws_accept_key(keybuf, accept, sizeof(accept));
    }
    if (s->mode == 2) {
        accept[0] = accept[0] == 'A' ? 'B' : 'A';
    }
    /* 响应头与第一个帧（"welcome"）放在同一次发送里：客户端必须把多读到的字节留给帧解析 */
    n = snprintf(resp, sizeof(resp),
                 "HTTP/1.1 101 Switching Protocols\r\n"
                 "Upgrade: WebSocket\r\n"
                 "Connection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: %s\r\n"
                 "\r\n",
                 accept);
    resp[n++] = (char)0x81;
    resp[n++] = 7;
    memcpy(resp + n, "welcome", 7);
    n += 7;
    oih_sock_send(c, resp, (size_t)n, 5000);
    if (s->mode == 2) {
        goto done;
    }

    payload = (uint8_t *)malloc(128 * 1024);
    REQUIRE(payload != NULL);
    s->all_masked = true;
    for (;;) {
        uint8_t hdr[8], mask[4];
        int opcode;
        uint64_t len;
        size_t i;

        if (srv_read_full(c, hdr, 2) != 0) {
            break;
        }
        opcode = hdr[0] & 0x0F;
        if (!(hdr[1] & 0x80)) {
            s->all_masked = false; /* 客户端帧必须带掩码 */
            break;
        }
        len = hdr[1] & 0x7F;
        if (len == 126) {
            if (srv_read_full(c, hdr, 2) != 0) {
                break;
            }
            len = oih_get_be16(hdr);
        } else if (len == 127) {
            if (srv_read_full(c, hdr, 8) != 0) {
                break;
            }
            len = oih_get_be32(hdr + 4);
        }
        if (len > 128 * 1024 || srv_read_full(c, mask, 4) != 0 || srv_read_full(c, payload, (size_t)len) != 0) {
            break;
        }
        for (i = 0; i < (size_t)len; i++) {
            payload[i] ^= mask[i & 3];
        }
        if (opcode == 0xA) {
            s->got_pong = len == 2 && memcmp(payload, "pp", 2) == 0;
            continue;
        }
        if (opcode == 0x8) {
            s->got_close = true;
            srv_send_frame(c, 1, 0x8, payload, (size_t)len);
            break;
        }
        if (s->n_frames < 16) {
            s->opcodes[s->n_frames] = opcode;
            s->lengths[s->n_frames] = (size_t)len;
        }
        s->n_frames++;
        if (len == 3 && memcmp(payload, "bye", 3) == 0) {
            /* 服务端主动关闭 */
            static const uint8_t status[2] = { 0x03, 0xE8 };
            srv_send_frame(c, 1, 0x8, status, 2);
            continue;
        }
        /* 回显前插入一个 Ping，并把回显拆成两个分片（首片 + 延续帧） */
        srv_send_frame(c, 1, 0x9, (const uint8_t *)"pp", 2);
        if (len >= 2) {
            size_t half = (size_t)len / 2;
            srv_send_frame(c, 0, opcode, payload, half);
            srv_send_frame(c, 1, 0x0, payload + half, (size_t)len - half);
        } else {
            srv_send_frame(c, 1, opcode, payload, (size_t)len);
        }
    }
    free(payload);
done:
    oih_sock_shutdown(c);
    oih_sock_close(c);
}

static void server_start(ws_server_t *s, int mode, uint16_t *port)
{
    memset(s, 0, sizeof(*s));
    s->mode = mode;
    s->listener = test_listen(port);
    s->thread = oih_thread_create(ws_server_thread, s, 0);
    REQUIRE(s->thread != NULL);
}

static void server_join(ws_server_t *s)
{
    oih_thread_join(s->thread);
    oih_sock_shutdown(s->listener);
    oih_sock_close(s->listener);
}

static void test_ws_echo(void)
{
    ws_server_t srv;
    uint16_t port;
    char url[128], err[128];
    oih_stream_t *ws;
    uint8_t buf[70000], *big;
    static const uint8_t bin[3] = { 0xFF, 0xFE, 0x00 };
    const char *text = "{\"hello\":\"websocket\",\"n\":12345}";
    size_t i;

    server_start(&srv, 0, &port);
    snprintf(url, sizeof(url), "ws://127.0.0.1:%u/echo/path?x=1&y=2#frag", (unsigned)port);
    ws = oih_ws_dial(url, "chat", "HTTP://Example.COM/App", 5000, err, sizeof(err));
    REQUIRE(ws != NULL);

    /* 握手响应后紧跟的帧不能丢 */
    CHECK(oih_stream_read_full(ws, buf, 7, 5000) == OIH_OK);
    CHECK(memcmp(buf, "welcome", 7) == 0);

    /* 文本负载 → 文本帧；回显被拆成两个分片，负载直通 */
    CHECK(ws->write(ws, text, strlen(text)) == (int)strlen(text));
    CHECK(oih_stream_read_full(ws, buf, strlen(text), 5000) == OIH_OK);
    CHECK(memcmp(buf, text, strlen(text)) == 0);

    /* 非 UTF-8 负载 → 二进制帧 */
    CHECK(ws->write(ws, bin, sizeof(bin)) == (int)sizeof(bin));
    CHECK(oih_stream_read_full(ws, buf, sizeof(bin), 5000) == OIH_OK);
    CHECK(memcmp(buf, bin, sizeof(bin)) == 0);

    /* 16 位与 64 位长度 */
    big = (uint8_t *)malloc(70000);
    REQUIRE(big != NULL);
    for (i = 0; i < 70000; i++) {
        big[i] = (uint8_t)('a' + i % 26);
    }
    CHECK(ws->write(ws, big, 300) == 300);
    CHECK(oih_stream_read_full(ws, buf, 300, 5000) == OIH_OK);
    CHECK(memcmp(buf, big, 300) == 0);
    CHECK(ws->write(ws, big, 70000) == 70000);
    CHECK(oih_stream_read_full(ws, buf, 70000, 10000) == OIH_OK);
    CHECK(memcmp(buf, big, 70000) == 0);
    free(big);

    /* 读超时不破坏帧同步 */
    CHECK(ws->read(ws, buf, 16, 100) == OIH_TIMEOUT);
    CHECK(ws->write(ws, "x", 1) == 1);
    CHECK(oih_stream_read_full(ws, buf, 1, 5000) == OIH_OK && buf[0] == 'x');

    /* 服务端发 Close：读到 EOF，之后写失败 */
    CHECK(ws->write(ws, "bye", 3) == 3);
    CHECK(ws->read(ws, buf, 16, 5000) == 0);
    CHECK(ws->read(ws, buf, 16, 100) == 0);
    CHECK(ws->write(ws, "late", 4) == OIH_ERR);
    oih_stream_destroy(ws);
    server_join(&srv);

    /* 服务端观察到的握手与帧 */
    CHECK(strncmp(srv.request, "GET /echo/path?x=1&y=2 HTTP/1.1\r\n", 33) == 0);
    {
        char host_line[64];
        snprintf(host_line, sizeof(host_line), "\r\nHost: 127.0.0.1:%u\r\n", (unsigned)port);
        CHECK(strstr(srv.request, host_line) != NULL);
    }
    CHECK(strstr(srv.request, "\r\nUpgrade: websocket\r\n") != NULL);
    CHECK(strstr(srv.request, "\r\nConnection: Upgrade\r\n") != NULL);
    CHECK(strstr(srv.request, "\r\nSec-WebSocket-Version: 13\r\n") != NULL);
    CHECK(strstr(srv.request, "\r\nSec-WebSocket-Protocol: chat\r\n") != NULL);
    CHECK(strstr(srv.request, "\r\nOrigin: http://example.com/app\r\n") != NULL); /* 与 Go 一样转小写 */
    CHECK(srv.all_masked);
    CHECK(srv.got_pong);
    CHECK(srv.got_close);
    CHECK(srv.n_frames == 6);
    CHECK(srv.opcodes[0] == 1 && srv.lengths[0] == strlen(text));
    CHECK(srv.opcodes[1] == 2 && srv.lengths[1] == 3);
    CHECK(srv.opcodes[2] == 1 && srv.lengths[2] == 300);
    CHECK(srv.opcodes[3] == 1 && srv.lengths[3] == 70000);
    CHECK(srv.opcodes[4] == 1 && srv.lengths[4] == 1);
    CHECK(srv.opcodes[5] == 1 && srv.lengths[5] == 3);
}

/* 客户端主动关闭：发出 Close 帧 */
static void test_ws_client_close(void)
{
    ws_server_t srv;
    uint16_t port;
    char url[128], err[128];
    oih_stream_t *ws;
    uint8_t buf[16];

    server_start(&srv, 0, &port);
    snprintf(url, sizeof(url), "ws://127.0.0.1:%u", (unsigned)port);
    ws = oih_ws_dial(url, "", NULL, 5000, err, sizeof(err));
    REQUIRE(ws != NULL);
    CHECK(oih_stream_read_full(ws, buf, 7, 5000) == OIH_OK);
    oih_stream_destroy(ws);
    server_join(&srv);
    CHECK(srv.got_close);
    CHECK(strncmp(srv.request, "GET / HTTP/1.1\r\n", 16) == 0); /* 空路径按 "/" 请求 */
    CHECK(strstr(srv.request, "Origin:") == NULL);
    CHECK(strstr(srv.request, "Sec-WebSocket-Protocol:") == NULL);
}

static void test_ws_handshake_failures(void)
{
    ws_server_t srv;
    uint16_t port;
    char url[128], err[160];

    /* 服务端不是 WebSocket */
    server_start(&srv, 1, &port);
    snprintf(url, sizeof(url), "ws://127.0.0.1:%u/", (unsigned)port);
    err[0] = '\0';
    CHECK(oih_ws_dial(url, "", "", 5000, err, sizeof(err)) == NULL);
    CHECK(strstr(err, "bad status") != NULL);
    server_join(&srv);

    /* Sec-WebSocket-Accept 不匹配 */
    server_start(&srv, 2, &port);
    snprintf(url, sizeof(url), "ws://127.0.0.1:%u/", (unsigned)port);
    err[0] = '\0';
    CHECK(oih_ws_dial(url, "", "", 5000, err, sizeof(err)) == NULL);
    CHECK(strstr(err, "mismatch") != NULL);
    server_join(&srv);

    /* 连不上 / URL 非法 */
    {
        uint16_t dead;
        oih_sock_t *l = test_listen(&dead);
        oih_sock_shutdown(l);
        oih_sock_close(l);
        snprintf(url, sizeof(url), "ws://127.0.0.1:%u/", (unsigned)dead);
        CHECK(oih_ws_dial(url, "", "", 2000, err, sizeof(err)) == NULL);
    }
    CHECK(oih_ws_dial("http://127.0.0.1/", "", "", 1000, err, sizeof(err)) == NULL);
    CHECK(oih_ws_dial("ws://", "", "", 1000, err, sizeof(err)) == NULL);
    CHECK(oih_ws_dial("ws://:80/", "", "", 1000, err, sizeof(err)) == NULL);
    CHECK(oih_ws_dial("ws://127.0.0.1:0/", "", "", 1000, err, sizeof(err)) == NULL);
    CHECK(oih_ws_dial(NULL, "", "", 1000, err, sizeof(err)) == NULL);
    if (!oih_tls_available()) {
        CHECK(oih_ws_dial("wss://127.0.0.1:1/", "", "", 1000, err, sizeof(err)) == NULL);
    }
}

int main(void)
{
    test_init();
    RUN(test_ws_echo);
    RUN(test_ws_client_close);
    RUN(test_ws_handshake_failures);
    TEST_MAIN_END();
}
