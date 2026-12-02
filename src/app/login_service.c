#include "login_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_config.h"
#include "oih/oih_log.h"
#include "oih/oih_util.h"

#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC

#include "oih/oih_grpc.h"

static const char *TAG = "grpc";

#define METHOD_CHECK "/pb.GatewayLoginManager/CheckGatewayLoginStatus"
#define METHOD_LOGIN "/pb.GatewayLoginManager/LoginServerByToken"
#define MAX_TOKEN    4096

struct login_service {
    oih_gateway_t *gw;
    login_saved_fn on_login;
    void *user;
    oih_grpc_server_t *server;
    oih_mutex_t *mx; /* 串行化 LoginServerByToken："是否已登录"的检查与添加服务器必须是原子的 */
};

size_t login_response_encode(uint8_t *out, size_t cap, int code, const char *message, bool login_status)
{
    oih_pb_writer_t w;
    oih_pb_writer_init(&w, out, cap);
    oih_pb_put_int32(&w, 1, code);
    oih_pb_put_string(&w, 2, message);
    oih_pb_put_bool(&w, 3, login_status);
    return w.overflow ? 0 : w.len;
}

int login_token_decode(const uint8_t *msg, size_t len, char *out, size_t cap)
{
    oih_pb_reader_t r;
    oih_pb_field_t f;
    int rc;

    out[0] = '\0';
    oih_pb_reader_init(&r, msg, len);
    while ((rc = oih_pb_next(&r, &f)) == 1) {
        if (f.number == 1 && f.wire_type == OIH_PB_LEN) {
            if (f.len >= cap || memchr(f.data, '\0', f.len) != NULL) {
                return -1;
            }
            memcpy(out, f.data, f.len);
            out[f.len] = '\0';
        }
    }
    return rc == 0 ? 0 : -1;
}

static void reply_login_response(oih_grpc_call_t *call, oih_gateway_t *gw, int code, const char *message)
{
    uint8_t buf[320];
    size_t n = login_response_encode(buf, sizeof(buf), code, message, oih_gateway_logged(gw));
    if (n == 0 && (code != 0 || message[0] || oih_gateway_logged(gw))) {
        oih_grpc_fail(call, OIH_GRPC_INTERNAL, "response too large");
        return;
    }
    oih_grpc_reply(call, buf, n);
}

/* 去掉首尾的空白（App 里粘贴的 token 常带换行） */
static char *trim(char *s)
{
    size_t n;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
    return s;
}

static void do_login(login_service_t *s, oih_grpc_call_t *call)
{
    char *buf = (char *)malloc(MAX_TOKEN);
    char run_id[64], text[128];
    const char *token;
    int rc;

    if (!buf) {
        oih_grpc_fail(call, OIH_GRPC_INTERNAL, "out of memory");
        return;
    }
    if (login_token_decode(call->request, call->request_len, buf, MAX_TOKEN) != 0) {
        oih_grpc_fail(call, OIH_GRPC_INTERNAL, "cannot decode request message");
        free(buf);
        return;
    }
    token = trim(buf);
    /* 与 Go 版一致：独立运行的网关已登录时不接受再次注入 */
    if (oih_gateway_logged(s->gw)) {
        reply_login_response(call, s->gw, 1, "网关已经登录服务器");
        free(buf);
        return;
    }
    run_id[0] = '\0';
    rc = oih_gateway_add_server(s->gw, token, run_id);
    if (rc == OIH_GW_ERR_TOKEN) {
        /* Go 版在 token 无法解析时返回 gRPC 错误（处理函数的 error 非空），这里保持一致 */
        OIH_LOGW(TAG, "LoginServerByToken: token 无法解析");
        oih_grpc_fail(call, OIH_GRPC_UNKNOWN, "decode token failed");
    } else if (rc == OIH_GW_ERR_EXISTS) {
        snprintf(text, sizeof(text), "runId %s already exists", run_id);
        reply_login_response(call, s->gw, 1, text);
    } else if (rc != OIH_OK) {
        reply_login_response(call, s->gw, 1, "out of resources");
    } else {
        OIH_LOGI(TAG, "经本地 gRPC 注入 token，登录服务器: %s", run_id);
        if (s->on_login) {
            s->on_login(run_id, token, s->user);
        }
        reply_login_response(call, s->gw, 0, "登录成功！");
    }
    free(buf);
}

static void login_handler(oih_grpc_call_t *call, void *user)
{
    login_service_t *s = (login_service_t *)user;
    char text[160];

    if (strcmp(call->path, METHOD_CHECK) == 0) {
        reply_login_response(call, s->gw, 0, "网关登录状态");
    } else if (strcmp(call->path, METHOD_LOGIN) == 0) {
        oih_mutex_lock(s->mx);
        do_login(s, call);
        oih_mutex_unlock(s->mx);
    } else {
        snprintf(text, sizeof(text), "unknown method %.120s", call->path);
        oih_grpc_fail(call, OIH_GRPC_UNIMPLEMENTED, text);
    }
}

login_service_t *login_service_start(oih_gateway_t *gw, int port, login_saved_fn on_login, void *user)
{
    login_service_t *s;

    if (port <= 0 || port > 65535) {
        return NULL;
    }
    s = (login_service_t *)calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->gw = gw;
    s->on_login = on_login;
    s->user = user;
    s->mx = oih_mutex_new();
    s->server = s->mx ? oih_grpc_server_start(NULL, (uint16_t)port, login_handler, s) : NULL;
    if (!s->server) {
        OIH_LOGW(TAG, "gRPC 监听失败: 无法监听端口 %d（可能已被占用）", port);
        if (s->mx) {
            oih_mutex_free(s->mx);
        }
        free(s);
        return NULL;
    }
    OIH_LOGI(TAG, "Grpc 监听端口: %d", port);
    return s;
}

void login_service_stop(login_service_t *s)
{
    if (!s) {
        return;
    }
    oih_grpc_server_stop(s->server);
    oih_mutex_free(s->mx);
    free(s);
}

#else /* 本构建不含 gRPC */

login_service_t *login_service_start(oih_gateway_t *gw, int port, login_saved_fn on_login, void *user)
{
    (void)gw;
    (void)port;
    (void)on_login;
    (void)user;
    return NULL;
}

void login_service_stop(login_service_t *s)
{
    (void)s;
}

size_t login_response_encode(uint8_t *out, size_t cap, int code, const char *message, bool login_status)
{
    (void)out;
    (void)cap;
    (void)code;
    (void)message;
    (void)login_status;
    return 0;
}

int login_token_decode(const uint8_t *msg, size_t len, char *out, size_t cap)
{
    (void)msg;
    (void)len;
    (void)out;
    (void)cap;
    return -1;
}

#endif
