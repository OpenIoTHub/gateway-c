/*
 * 网关配置文件（PROTOCOL §13，与 gateway-go 的 gateway-go.yaml 兼容）：
 *
 *   gatewayuuid: <uuid>
 *   logconfig:
 *       enablestdout: true
 *       logfilepath: ""
 *   http_service_port: 34323
 *   loginwithtokenmap:
 *       <RunId>: <gateway token>
 *   capabilities:                    # 可选
 *       disabled: [ssh, tap, tun]
 *       files: {...}                 # 本实现不提供 files，只负责原样保留
 *
 * 这里实现一个够用的 YAML 子集读写器：顶层与一层嵌套的块映射、行内空映射 `{}`、
 * 简单的行内映射 `{a: b, c: d}`、标量（裸 / 单引号 / 双引号）与注释。缩进宽度不限。
 * capabilities 小节另行处理：原文整段保留，只从中读出 disabled（行内序列或块序列）。
 */
#ifndef OIH_APP_CONFIG_H
#define OIH_APP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#define GWC_DEFAULT_HTTP_PORT 34323
#define GWC_DEFAULT_GRPC_PORT 55443 /* 本地 gRPC（GatewayLoginManager），与 gateway-go 的 GRpcPort 一致 */
#define GWC_DEFAULT_FILE_NAME "gateway-go.yaml" /* 与 gateway-go 共用同一个配置文件名 */

typedef struct {
    char *run_id;
    char *token;
} gwc_token_t;

typedef struct {
    char uuid[64];
    bool enable_stdout;
    char *log_file; /* 可能为 NULL（等同空串） */
    int http_port;
    gwc_token_t *tokens;
    int n_tokens;
    /* 可选的 capabilities 小节（PROTOCOL §13）。gateway-c 只用其中的 disabled；整段原文保留并在回写时
     * 原样输出（含本实现不用的 files 子键与注释），文件里没有这个键时回写也不添加。 */
    char *capabilities_raw; /* 从键所在行起的原文，行间以 \n 分隔、末尾无换行；NULL 表示文件里没有 */
    char *disabled_caps;    /* capabilities.disabled 的各项，逗号分隔（如 "ssh,tap,tun"）；没有为 NULL */
} gwc_config_t;

/* 默认值：随机 v4 uuid、输出到 stdout、端口 34323、无 token。 */
void gwc_init_default(gwc_config_t *c);
void gwc_free(gwc_config_t *c);

/* 解析 YAML 文本并覆盖 c 中出现的字段（未出现的保持原值，与 Go 的 yaml.Unmarshal 一致）。
 * 0 成功；-1 语法错误（err 给出行号与原因）。 */
int gwc_parse(gwc_config_t *c, const char *text, char *err, size_t errcap);
/* 生成与 yaml.v3 输出等价的 YAML 文本（调用者 free）。 */
char *gwc_dump(const gwc_config_t *c);

int gwc_load(gwc_config_t *c, const char *path, char *err, size_t errcap);
int gwc_save(const gwc_config_t *c, const char *path, char *err, size_t errcap);

/* 添加或替换 token。0 成功。 */
int gwc_set_token(gwc_config_t *c, const char *run_id, const char *token);
/* 删除 token。0 成功，-1 不存在。 */
int gwc_del_token(gwc_config_t *c, const char *run_id);

#endif /* OIH_APP_CONFIG_H */
