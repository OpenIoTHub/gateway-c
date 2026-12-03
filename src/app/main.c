/*
 * gateway-c 命令行程序（对应 gateway-go 的 main.go + services/startup.go）。
 *
 *   gateway-c [-c <配置文件>] [-t <token>]     运行网关
 *   gateway-c init [-c <配置文件>]             生成配置文件模板
 *   gateway-c -v | --version                   打印版本
 *
 * 环境变量：GatewayConfigFilePath、GatewayLoginToken（命令行参数优先）。
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* localtime_r / mkdir */
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#include "advertise.h"
#include "autosetup.h"
#include "config.h"
#include "http_server.h"
#include "login_service.h"
#include "oih/oih_gateway.h"
#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "qr.h"

#ifndef OIH_BUILD_COMMIT
#define OIH_BUILD_COMMIT ""
#endif
#ifndef OIH_BUILD_DATE
#define OIH_BUILD_DATE ""
#endif
#ifndef OIH_BUILD_BY
#define OIH_BUILD_BY ""
#endif

static const char *TAG = "main";

/* 首次运行没申请到凭据时的重试间隔：从 10 秒起逐次加倍，最长约 5 分钟 */
#define AUTOSETUP_RETRY_MIN_MS 10000u
#define AUTOSETUP_RETRY_MAX_MS 320000u

/* 可选能力的编译开关（由 CMake 按选项定义，见 oih_config.h） */
#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC
#define FEATURE_GRPC "yes"
#else
#define FEATURE_GRPC "no"
#endif
#if defined(OIH_ENABLE_MDNS_RESPONDER) && OIH_ENABLE_MDNS_RESPONDER
#define FEATURE_MDNS_RESPONDER "yes"
#else
#define FEATURE_MDNS_RESPONDER "no"
#endif
#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
#define FEATURE_SSH "yes"
#else
#define FEATURE_SSH "no"
#endif
#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
#define FEATURE_TUNTAP "yes"
#else
#define FEATURE_TUNTAP "no"
#endif

/* ---------------- 全局状态 ---------------- */

static volatile sig_atomic_t g_stop = 0;

typedef struct {
    gwc_config_t config;
    oih_mutex_t *mx; /* 保护 config 与配置文件的写入 */
    char config_path[1024];
    bool use_config_file; /* -t 模式不落盘 */
    bool ipv6_listen;     /* --ipv6-listen / GatewayEnableIPv6Listen：开启无认证的 IPv6 直连监听 */
    int grpc_port;        /* --grpc-port / GatewayGrpcPort：本地 gRPC 端口 */
    int http_port;        /* --http-port：内置 HTTP 页面的端口，覆盖配置文件的 http_service_port；0 表示没有给出 */
    const char *http_addr;     /* --http-addr：HTTP 页面只监听这个地址（IP 字面量）；NULL 为全部地址 */
    const char *disabled_caps; /* --disable：在配置文件的 capabilities.disabled 之外再关掉的能力 */
    bool quiet;                /* --quiet：不向终端画 logo 与二维码（输出进系统日志的场合，如 OpenWrt 的 procd） */
    bool login_changed;   /* 经本地 gRPC 新登录了服务器：主循环据此更新 mDNS 通告（受 mx 保护） */
    bool need_autosetup;  /* 配置里没有任何 token：启动后向管理后端自动申请 */
    oih_gateway_t *gw;
} app_t;

static app_t g_app;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ---------------- 日志输出（对应 config/logging.go） ---------------- */

static struct {
    oih_mutex_t *mx;
    bool to_stdout;
    bool millis;
    FILE *file;
} g_log;

static void log_sink(oih_log_level_t level, const char *tag, const char *line, void *user)
{
    static const char *const lv[] = { "DEBUG ", "", "WARN ", "ERROR " };
    char stamp[32];
    time_t now = time(NULL);
    struct tm tmv;
    FILE *console;

    (void)user;
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    strftime(stamp, sizeof(stamp), "%Y/%m/%d %H:%M:%S", &tmv);
    if (g_log.millis) {
        /* 调试级别时附带毫秒（取自单调时钟的低位，仅用于观察时间间隔） */
        size_t len = strlen(stamp);
        snprintf(stamp + len, sizeof(stamp) - len, ".%03u", (unsigned)(oih_pal_now_ms() % 1000u));
    }

    /* 与 Go 版一致：未配置任何输出目标时保持默认（stderr） */
    console = g_log.to_stdout ? stdout : (g_log.file ? NULL : stderr);
    oih_mutex_lock(g_log.mx);
    if (console) {
        fprintf(console, "%s %s[%s] %s\n", stamp, lv[level <= OIH_LOG_ERROR ? level : OIH_LOG_ERROR], tag, line);
        fflush(console);
    }
    if (g_log.file) {
        fprintf(g_log.file, "%s %s[%s] %s\n", stamp, lv[level <= OIH_LOG_ERROR ? level : OIH_LOG_ERROR], tag, line);
        fflush(g_log.file);
    }
    oih_mutex_unlock(g_log.mx);
}

static void setup_logging(const gwc_config_t *c)
{
    g_log.to_stdout = c->enable_stdout;
    if (c->log_file && c->log_file[0]) {
        FILE *f = fopen(c->log_file, "a");
        if (!f) {
            fprintf(stderr, "打开日志文件失败: %s\n", c->log_file);
            exit(1);
        }
        g_log.file = f;
    }
}

/* ---------------- 版本与帮助 ---------------- */

static void print_version(void)
{
    printf("gateway-c version %s\ncommit: %s\nbuilt at: %s\nbuilt by: %s\n", OIH_GATEWAY_VERSION, OIH_BUILD_COMMIT,
           OIH_BUILD_DATE, OIH_BUILD_BY);
    /* 本构建包含的可选能力（测试脚本按这一行判断，格式请保持稳定） */
    printf("os/arch: %s/%s, tls: %s, grpc: %s, mdns-advertise: %s, ssh: %s, tap: %s\n", oih_pal_os(), oih_pal_arch(),
           oih_tls_available() ? "yes" : "no", FEATURE_GRPC, FEATURE_MDNS_RESPONDER, FEATURE_SSH, FEATURE_TUNTAP);
}

static void print_usage(void)
{
    printf("NAME:\n"
           "   gateway-c - -c [config file path]\n\n"
           "USAGE:\n"
           "   gateway-c [global options] command [command options]\n\n"
           "VERSION:\n"
           "   %s\n\n"
           "COMMANDS:\n"
           "   init, i  init config file\n"
           "   test, t  test this command\n"
           "   help, h  Shows a list of commands or help for one command\n\n"
           "GLOBAL OPTIONS:\n"
           "   --config value, -c value  config file path (default: \"./%s\") [$GatewayConfigFilePath]\n"
           "   --token value, -t value   login server by gateway token [$GatewayLoginToken]\n"
           "   --ipv6-listen             accept direct IPv6 connections (unauthenticated, off by default)\n"
           "                             [$GatewayEnableIPv6Listen=1]\n"
           "   --grpc-port value         local gRPC (GatewayLoginManager) port (default: %d) [$GatewayGrpcPort]\n"
           "   --http-port value         built-in web page port, overrides http_service_port of the config file\n"
           "   --http-addr value         only listen for the web page on this IP address (default: all addresses)\n"
           "   --disable value           comma separated capabilities to turn off, in addition to the config file\n"
           "   --quiet                   do not draw the logo and the QR code on the terminal\n"
           "   --help, -h                show help\n"
           "   --version, -v             print the version\n",
           OIH_GATEWAY_VERSION, GWC_DEFAULT_FILE_NAME, GWC_DEFAULT_GRPC_PORT);
}

static void print_logo(void)
{
    puts("                                                                             ");
    puts(" ,-----.                       ,--.      ,--------.,--.  ,--.        ,--.    ");
    puts("'  .-.  ' ,---.  ,---. ,--,--, |  | ,---.'--.  .--'|  '--'  |,--.,--.|  |-.  ");
    puts("|  | |  || .-. || .-. :|      \\|  || .-. |  |  |   |  .--.  ||  ||  || .-. ' ");
    puts("'  '-'  '| '-' '\\   --.|  ||  ||  |' '-' '  |  |   |  |  |  |'  ''  '| `-' | ");
    puts(" `-----' |  |-'  `----'`--''--'`--' `---'   `--'   `--'  `--' `----'  `---'   ");
    puts("         `--'               gateway-c (C port of github.com/OpenIoTHub/gateway-go)");
    fflush(stdout);
}

/* ---------------- 配置文件 ---------------- */

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return true;
    }
    return false;
}

/* 逐级创建配置文件所在目录（对应 os.MkdirAll） */
static void make_parent_dirs(const char *path)
{
    char buf[1024];
    size_t i, len;

    snprintf(buf, sizeof(buf), "%s", path);
    len = strlen(buf);
    for (i = 1; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
#ifdef _WIN32
            _mkdir(buf);
#else
            mkdir(buf, 0755);
#endif
            buf[i] = saved;
        }
    }
}

/* 生成配置文件模板（对应 config.InitConfigFile） */
static int init_config_file(const char *path)
{
    gwc_config_t c;
    char err[128];
    int rc;

    gwc_init_default(&c);
    make_parent_dirs(path);
    rc = gwc_save(&c, path, err, sizeof(err));
    gwc_free(&c);
    if (rc != 0) {
        fprintf(stderr, "写入配置文件模板出错，请检查本程序是否具有写入权限！或者手动创建配置文件。\n%s: %s\n", path,
                err);
        return -1;
    }
    printf("config created\n");
    return 0;
}

static void save_config_locked(void)
{
    char err[128];
    if (g_app.use_config_file && gwc_save(&g_app.config, g_app.config_path, err, sizeof(err)) != 0) {
        OIH_LOGW(TAG, "写入配置文件失败: %s", err);
    }
}

/* DeleteGatewayJwt：从配置中删除该 RunId 的 token 并回写 */
static int on_delete_token(const char *run_id, void *user)
{
    (void)user;
    oih_mutex_lock(g_app.mx);
    if (gwc_del_token(&g_app.config, run_id) == 0) {
        save_config_locked();
        OIH_LOGI(TAG, "已从配置中删除 %s 的登录凭据", run_id);
    }
    oih_mutex_unlock(g_app.mx);
    return 0;
}

/* 本地 gRPC 的 LoginServerByToken 登录成功：把 token 写入配置（对应 client/grpc.go） */
static void on_grpc_login(const char *run_id, const char *token, void *user)
{
    (void)user;
    oih_mutex_lock(g_app.mx);
    if (gwc_set_token(&g_app.config, run_id, token) == 0) {
        save_config_locked();
    }
    g_app.login_changed = true;
    oih_mutex_unlock(g_app.mx);
}

/* ---------------- 启动流程 ---------------- */

/* 终端二维码；--quiet 时只在日志里留一行链接（二维码改由管理界面或内置页面展示） */
static void show_qr(const char *run_id, const char *host)
{
    if (g_app.quiet) {
        char url[512];
        qr_gateway_url(run_id, host, url, sizeof(url));
        OIH_LOGI(TAG, "添加本网关的二维码内容: %s", url);
        return;
    }
    qr_display_by_id(run_id, host);
}

static void add_server_and_show_qr(const char *token)
{
    char run_id[64];
    oih_token_t claims;
    int rc = oih_gateway_add_server(g_app.gw, token, run_id);

    if (rc == OIH_GW_ERR_TOKEN) {
        OIH_LOGE(TAG, "添加服务器失败: decode token failed");
        return;
    }
    if (rc == OIH_GW_ERR_EXISTS) {
        OIH_LOGE(TAG, "添加服务器失败: runId %s already exists", run_id);
        return;
    }
    if (rc != OIH_OK) {
        OIH_LOGE(TAG, "添加服务器失败: out of resources");
        return;
    }
    if (oih_jwt_parse(token, &claims) == OIH_OK) {
        show_qr(claims.run_id, claims.host);
    }
}

static void start_with_token(const char *token)
{
    add_server_and_show_qr(token);
}

/* 读取配置文件。在创建网关之前进行：能力的裁剪（capabilities.disabled）创建时就要定下来 */
static bool load_config_file(void)
{
    char err[160];

    OIH_LOGI(TAG, "使用的配置文件位置： %s", g_app.config_path);
    if (gwc_load(&g_app.config, g_app.config_path, err, sizeof(err)) != 0) {
        OIH_LOGE(TAG, "解析配置文件失败: %s", err);
        return false;
    }
    if (strlen(g_app.config.uuid) < 35) {
        char uuid[37];
        oih_uuid_v4(uuid);
        snprintf(g_app.config.uuid, sizeof(g_app.config.uuid), "%s", uuid);
        save_config_locked();
    }
    setup_logging(&g_app.config);
    if (g_app.config.disabled_caps) {
        OIH_LOGI(TAG, "配置关闭的能力: %s", g_app.config.disabled_caps);
    }
    return true;
}

static void start_with_config_file(void)
{
    int i, n;
    char **tokens;

    if (g_app.config.n_tokens == 0) {
        /* 与 gateway-go 一致：没有任何凭据时向管理后端自动申请（本地服务启动之后进行，
         * 见 first_run_setup） */
        g_app.need_autosetup = true;
        return;
    }
    /* 先复制一份 token 列表：登录过程中配置可能被 DeleteGatewayJwt 修改 */
    oih_mutex_lock(g_app.mx);
    n = g_app.config.n_tokens;
    tokens = (char **)calloc((size_t)n, sizeof(*tokens));
    for (i = 0; tokens && i < n; i++) {
        size_t len = strlen(g_app.config.tokens[i].token) + 1;
        tokens[i] = (char *)malloc(len);
        if (tokens[i]) {
            memcpy(tokens[i], g_app.config.tokens[i].token, len);
        }
    }
    oih_mutex_unlock(g_app.mx);
    for (i = 0; tokens && i < n; i++) {
        if (tokens[i]) {
            add_server_and_show_qr(tokens[i]);
            free(tokens[i]);
        }
    }
    free(tokens);
}

/* 首次运行：向管理后端申请凭据并登录，把 token 写入配置，打印二维码
 * （对应 services/autosetup.go 的 AutoLoginAndDisplayQRCode）。
 * 返回 true 表示这次没成功、以后值得再试（网络还没通等）；false 表示已完成或不必再试。 */
static bool first_run_setup(void)
{
    autosetup_result_t *res = (autosetup_result_t *)calloc(1, sizeof(*res));
    char err[256], run_id[64];
    const char *id;
    int rc;

    if (!res) {
        return true;
    }
    if (oih_gateway_logged(g_app.gw)) {
        free(res); /* 已经有人经本地 gRPC 注入了 token */
        return false;
    }
    rc = autosetup_request(res, err, sizeof(err));
    if (rc != AUTOSETUP_OK) {
        bool retry = rc != AUTOSETUP_DISABLED;
        if (rc == AUTOSETUP_DISABLED) {
            OIH_LOGW(TAG, "配置文件中没有登录 token（loginwithtokenmap 为空），且%s。",
                     autosetup_available() ? "已通过 OIH_IOT_MANAGER_ADDR=off 关闭自动申请"
                                           : "本构建不含自动申请凭据的能力（需要 TLS 与 gRPC）");
        } else {
            OIH_LOGW(TAG, "自动登录失败: %s", err);
        }
        OIH_LOGW(TAG, "网关暂未连接任何服务器。可用 `-t <token>` 传入网关 token、把 token 写入配置文件的 "
                      "loginwithtokenmap，或在 App 中通过局域网添加本网关。");
        free(res);
        return retry;
    }
    if (oih_gateway_logged(g_app.gw)) {
        /* 申请期间已经有人经本地 gRPC 注入了 token：不再添加第二个服务器 */
        free(res);
        return false;
    }
    run_id[0] = '\0';
    rc = oih_gateway_add_server(g_app.gw, res->token, run_id);
    if (rc != OIH_OK) {
        OIH_LOGW(TAG, "自动登录失败: 管理后端返回的 token 无法使用");
        free(res);
        return true;
    }
    id = res->run_id[0] ? res->run_id : run_id; /* 与 Go 版一致：以二维码 URL 里的 id 作为配置的键 */
    oih_mutex_lock(g_app.mx);
    if (gwc_set_token(&g_app.config, id, res->token) == 0) {
        save_config_locked();
    }
    g_app.login_changed = true;
    oih_mutex_unlock(g_app.mx);
    OIH_LOGI(TAG, "已自动申请凭据并登录: %s", id);
    show_qr(id, res->host);
    free(res);
    return false;
}

/* 注册本机的 HTTP 服务，供 mDNSFind 返回（对应 client/http.go 的 RegisterService） */
static void register_http_service(int port)
{
    char uuid[37], id[64];
    const char *text[3];
    const char *ipv4[1] = { "127.0.0.1" };
    oih_service_entry_t e;

    oih_uuid_v4(uuid);
    snprintf(id, sizeof(id), "id=gateway-c@%s", uuid);
    text[0] = "name=gateway-c";
    text[1] = id;
    text[2] = "home-page=https://github.com/OpenIoTHub/gateway-go";
    memset(&e, 0, sizeof(e));
    e.instance = "localhost-gateway-c";
    e.service = "_http._tcp";
    e.domain = "local";
    e.hostname = "localhost";
    e.port = port;
    e.text = text;
    e.n_text = 3;
    e.ttl = 0;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = 1;
    oih_gateway_register_service(g_app.gw, &e);
}

/* 打印本网关提供的可增减能力（即 GetGatewayInfo 能力清单里的 id，PROTOCOL §6.1） */
static void log_capabilities(void)
{
    uint32_t caps = oih_gateway_capabilities(g_app.gw);
    char line[160];
    size_t len = 0;
    int i;

    line[0] = '\0';
    for (i = 0; i < OIH_CAP_COUNT; i++) {
        if ((caps & (1u << i)) && len + 16 < sizeof(line)) {
            len += (size_t)snprintf(line + len, sizeof(line) - len, "%s%s", len ? " " : "",
                                    oih_gateway_capability_id(i));
        }
    }
    OIH_LOGI(TAG, "提供的能力: %s", line[0] ? line : "(无)");
}

static int run_gateway(const char *token)
{
    oih_gateway_config_t cfg;
    http_server_t *http;
    login_service_t *grpc;
    advertise_t *mdns;
    bool config_ok = false;
    char *disabled = NULL;
    int left, http_port;
    uint64_t retry_at, retry_ms;

    if (!g_app.quiet) {
        print_logo();
    }
    g_app.mx = oih_mutex_new();
    g_log.mx = oih_mutex_new();
    if (!g_app.mx || !g_log.mx) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }
    g_log.to_stdout = true;
    oih_log_set_sink(log_sink, NULL);
    /* 日志级别：环境变量 OIH_LOG_LEVEL=debug|info|warn|error（缺省 info） */
    {
        const char *lvl = getenv("OIH_LOG_LEVEL");
        if (lvl && strcmp(lvl, "debug") == 0) {
            oih_log_set_level(OIH_LOG_DEBUG);
            g_log.millis = true;
        } else if (lvl && strcmp(lvl, "warn") == 0) {
            oih_log_set_level(OIH_LOG_WARN);
        } else if (lvl && strcmp(lvl, "error") == 0) {
            oih_log_set_level(OIH_LOG_ERROR);
        }
    }
    gwc_init_default(&g_app.config);

    g_app.use_config_file = !(token && token[0]);
    if (g_app.use_config_file) {
        if (!file_exists(g_app.config_path)) {
            init_config_file(g_app.config_path);
        }
        config_ok = load_config_file();
    }

    oih_gateway_config_init(&cfg);
    cfg.version = OIH_GATEWAY_VERSION;
    cfg.on_delete_token = on_delete_token;
    cfg.disabled_caps = g_app.config.disabled_caps; /* -t 模式没有配置文件：只有 --disable 起作用 */
    if (g_app.disabled_caps && g_app.disabled_caps[0]) {
        /* 命令行与配置文件的并集（核心按逗号或空白切分，重复的 id 无妨） */
        const char *from_file = g_app.config.disabled_caps ? g_app.config.disabled_caps : "";
        size_t cap = strlen(from_file) + strlen(g_app.disabled_caps) + 2;
        disabled = (char *)malloc(cap);
        if (!disabled) {
            fprintf(stderr, "out of memory\n");
            return 1;
        }
        snprintf(disabled, cap, "%s,%s", from_file, g_app.disabled_caps);
        cfg.disabled_caps = disabled;
        OIH_LOGI(TAG, "命令行关闭的能力: %s", g_app.disabled_caps);
    }
    g_app.gw = oih_gateway_new(&cfg);
    free(disabled); /* 核心不保留这个指针 */
    if (!g_app.gw) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }
    log_capabilities();

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (!g_app.use_config_file) {
        start_with_token(token);
    } else if (config_ok) {
        start_with_config_file();
    }

    if (g_app.ipv6_listen) {
        /* OIH_PUBLIC_IPV6：GetIPv6Addr 对外报告的地址；不设置时自动取本机的全球单播地址 */
        const char *pub = getenv("OIH_PUBLIC_IPV6");
        if (pub && pub[0] && oih_gateway_set_public_ipv6(g_app.gw, pub) != OIH_OK) {
            OIH_LOGW(TAG, "忽略 OIH_PUBLIC_IPV6: %s 不是合法的 IPv6 地址", pub);
        }
        oih_gateway_start_ipv6_listener(g_app.gw); /* 成功与否核心都会打印日志 */
    }

    http_port = g_app.http_port > 0 ? g_app.http_port : g_app.config.http_port;
    register_http_service(http_port);
    http = http_port > 0 ? http_server_start_at(g_app.gw, g_app.http_addr, http_port) : NULL;
    if (!http) {
        OIH_LOGW(TAG, "HTTP 服务启动失败: 无法监听 %s 的端口 %d（可能已被占用），继续运行",
                 g_app.http_addr ? g_app.http_addr : "*", http_port);
    }

    /* 本地 gRPC（GatewayLoginManager）与 mDNS 通告：与 Go 版一致，gRPC 监听成功才通告 */
    grpc = login_service_start(g_app.gw, g_app.grpc_port, on_grpc_login, NULL);
    mdns = grpc ? advertise_start(g_app.gw, g_app.config.uuid, g_app.grpc_port) : NULL;

    /* 本地服务已就绪（App 此时已能经局域网注入 token），再去访问管理后端 */
    if (g_app.need_autosetup && !g_stop) {
        g_app.need_autosetup = first_run_setup();
    }
    retry_ms = AUTOSETUP_RETRY_MIN_MS;
    retry_at = oih_pal_now_ms() + retry_ms;

    while (!g_stop) {
        bool changed;
        oih_pal_sleep_ms(100);
        /* 开机时外网往往还没通（路由器上尤其如此）：没申请到凭据就隔一阵再试，间隔逐次加倍 */
        if (g_app.need_autosetup && oih_pal_now_ms() >= retry_at) {
            g_app.need_autosetup = first_run_setup();
            if (retry_ms < AUTOSETUP_RETRY_MAX_MS) {
                retry_ms *= 2;
            }
            retry_at = oih_pal_now_ms() + retry_ms;
        }
        oih_mutex_lock(g_app.mx);
        changed = g_app.login_changed;
        g_app.login_changed = false;
        oih_mutex_unlock(g_app.mx);
        if (changed && mdns) {
            /* TXT 里的 run_id / server_host 变了：重新通告 */
            advertise_stop(mdns);
            mdns = advertise_start(g_app.gw, g_app.config.uuid, g_app.grpc_port);
        }
    }

    OIH_LOGI(TAG, "收到退出信号，正在停止…");
    advertise_stop(mdns); /* 先发 goodbye */
    login_service_stop(grpc);
    http_server_stop(http);
    left = oih_gateway_stop(g_app.gw, 1500);
    if (left == 0) {
        oih_gateway_free(g_app.gw);
        gwc_free(&g_app.config);
    }
    if (g_log.file) {
        fclose(g_log.file);
        g_log.file = NULL;
    }
    return 0;
}

/* ---------------- 命令行 ---------------- */

/* 十进制端口号（1..65535）。0 成功。 */
static int parse_port(const char *s, int *out)
{
    long v = 0;
    const char *p = s;
    if (!*p) {
        return -1;
    }
    for (; *p; p++) {
        if (*p < '0' || *p > '9' || v > 65535) {
            return -1;
        }
        v = v * 10 + (*p - '0');
    }
    if (v < 1 || v > 65535) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

int main(int argc, char **argv)
{
    const char *config_path = NULL;
    const char *token = NULL;
    const char *command = NULL;
    const char *env;
    int i;

#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8); /* 日志与二维码都是 UTF-8 */
    setvbuf(stdout, NULL, _IONBF, 0);
#else
    setvbuf(stdout, NULL, _IOLBF, 0); /* 输出被重定向到文件时也按行落盘 */
#endif
    if (oih_pal_init() != OIH_OK) {
        fprintf(stderr, "platform init failed\n");
        return 1;
    }

    /* 缺省值：环境变量（SNAP 环境下配置文件放在 $SNAP_USER_DATA） */
    env = getenv("SNAP_USER_DATA");
    if (env && env[0]) {
        snprintf(g_app.config_path, sizeof(g_app.config_path), "%s/%s", env, GWC_DEFAULT_FILE_NAME);
    } else {
        snprintf(g_app.config_path, sizeof(g_app.config_path), "./%s", GWC_DEFAULT_FILE_NAME);
    }
    env = getenv("GatewayConfigFilePath");
    if (env && env[0]) {
        config_path = env;
    }
    env = getenv("GatewayLoginToken");
    if (env && env[0]) {
        token = env;
    }
    /* 与 gateway-rs 一致：非空且不是 "0" / "false" 即开启 */
    env = getenv("GatewayEnableIPv6Listen");
    g_app.ipv6_listen = env && env[0] && strcmp(env, "0") != 0 && strcmp(env, "false") != 0;
    g_app.grpc_port = GWC_DEFAULT_GRPC_PORT;
    env = getenv("GatewayGrpcPort");
    if (env && env[0] && parse_port(env, &g_app.grpc_port) != 0) {
        fprintf(stderr, "invalid GatewayGrpcPort: %s\n", env);
        return 2;
    }

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-c") == 0 || strcmp(a, "--config") == 0 || strcmp(a, "-config") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "flag needs an argument: %s\n", a);
                return 2;
            }
            config_path = argv[++i];
        } else if (strncmp(a, "--config=", 9) == 0) {
            config_path = a + 9;
        } else if (strncmp(a, "-c=", 3) == 0) {
            config_path = a + 3;
        } else if (strcmp(a, "-t") == 0 || strcmp(a, "--token") == 0 || strcmp(a, "-token") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "flag needs an argument: %s\n", a);
                return 2;
            }
            token = argv[++i];
        } else if (strncmp(a, "--token=", 8) == 0) {
            token = a + 8;
        } else if (strncmp(a, "-t=", 3) == 0) {
            token = a + 3;
        } else if (strcmp(a, "--ipv6-listen") == 0 || strcmp(a, "-ipv6-listen") == 0) {
            g_app.ipv6_listen = true;
        } else if (strcmp(a, "--grpc-port") == 0 || strcmp(a, "-grpc-port") == 0 ||
                   strncmp(a, "--grpc-port=", 12) == 0) {
            const char *v = strncmp(a, "--grpc-port=", 12) == 0 ? a + 12 : NULL;
            if (!v) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "flag needs an argument: %s\n", a);
                    return 2;
                }
                v = argv[++i];
            }
            if (parse_port(v, &g_app.grpc_port) != 0) {
                fprintf(stderr, "invalid value for --grpc-port: %s\n", v);
                return 2;
            }
        } else if (strcmp(a, "--quiet") == 0) {
            g_app.quiet = true;
        } else if (strcmp(a, "--http-port") == 0 || strncmp(a, "--http-port=", 12) == 0) {
            const char *v = a[11] == '=' ? a + 12 : NULL;
            if (!v) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "flag needs an argument: %s\n", a);
                    return 2;
                }
                v = argv[++i];
            }
            if (parse_port(v, &g_app.http_port) != 0) {
                fprintf(stderr, "invalid value for --http-port: %s\n", v);
                return 2;
            }
        } else if (strcmp(a, "--http-addr") == 0 || strncmp(a, "--http-addr=", 12) == 0) {
            oih_addr_t probe;
            const char *v = a[11] == '=' ? a + 12 : NULL;
            if (!v) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "flag needs an argument: %s\n", a);
                    return 2;
                }
                v = argv[++i];
            }
            if (oih_addr_parse(v, 0, &probe) != OIH_OK) {
                fprintf(stderr, "invalid value for --http-addr: %s (an IP address is expected)\n", v);
                return 2;
            }
            g_app.http_addr = v;
        } else if (strcmp(a, "--disable") == 0 || strncmp(a, "--disable=", 10) == 0) {
            const char *v = a[9] == '=' ? a + 10 : NULL;
            if (!v) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "flag needs an argument: %s\n", a);
                    return 2;
                }
                v = argv[++i];
            }
            g_app.disabled_caps = v;
        } else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
            print_version();
            return 0;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage();
            return 0;
        } else if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "flag provided but not defined: %s\n", a);
            print_usage();
            return 2;
        } else if (!command) {
            command = a;
        } else {
            fprintf(stderr, "unexpected argument: %s\n", a);
            return 2;
        }
    }
    if (config_path) {
        snprintf(g_app.config_path, sizeof(g_app.config_path), "%s", config_path);
    }

    if (command) {
        if (strcmp(command, "init") == 0 || strcmp(command, "i") == 0) {
            return init_config_file(g_app.config_path) == 0 ? 0 : 1;
        }
        if (strcmp(command, "test") == 0 || strcmp(command, "t") == 0) {
            printf("ok\n");
            return 0;
        }
        if (strcmp(command, "help") == 0 || strcmp(command, "h") == 0) {
            print_usage();
            return 0;
        }
        fprintf(stderr, "unknown command: %s\n", command);
        print_usage();
        return 2;
    }
    return run_gateway(token);
}
