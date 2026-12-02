#!/bin/sh
# gateway-c 与真实 Go 协议栈的互通测试（ctest 用例 go_interop）：
#
#   1. 本地 gRPC（pb.GatewayLoginManager）：用 grpc-go 客户端探测未登录 / 已登录的网关，
#      经 LoginServerByToken 注入 token 并确认它被写入配置文件；
#   2. 首次运行自动申请凭据：用 grpc-go + TLS 写的假管理后端（tests/gotools 的 mock-manager）
#      验证整条链路——证书校验、ALPN h2、申请成功后落盘、有 token 时不再访问、
#      OIH_IOT_MANAGER_ADDR=off、HTTPS_PROXY（CONNECT 隧道 / 代理不可达时不绕过）。
#
# 全程只使用本机回环：每次启动网关都显式设置 OIH_IOT_MANAGER_ADDR，绝不访问线上的管理后端。
#
#   用法：run_go_interop.sh <gateway-c 可执行文件>
#   退出码：0 通过；1 失败；77 跳过（没有 Go 工具链、无法构建测试工具，或本构建不含 gRPC）。
set -u

GW=${1:?usage: run_go_interop.sh <gateway-c binary>}
case $GW in
/*) ;;
*) GW=$(pwd)/$GW ;; # 网关在各自的工作目录里运行，需要绝对路径
esac
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/oih-gwc-go.XXXXXX")
TOOLS=$WORK/oih-gwc-tools
PIDS=""
GW_PID=""

cleanup() {
    for p in $PIDS $GW_PID; do
        kill "$p" 2>/dev/null
    done
    wait 2>/dev/null
    if [ "${OIH_KEEP_WORK:-}" = "" ]; then
        rm -rf "$WORK"
    else
        echo "workdir kept: $WORK"
    fi
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*"
    for f in "$WORK"/*/gw.log; do
        [ -f "$f" ] && { echo "---- $f (tail) ----"; tail -25 "$f"; }
    done
    exit 1
}

VERSION=$("$GW" --version 2>&1) || fail "cannot run $GW --version"
case $VERSION in
*"grpc: yes"*) ;;
*) echo "SKIP: this build has no gRPC support"; exit 77 ;;
esac
HAVE_TLS=no
case $VERSION in *"tls: yes"*) HAVE_TLS=yes ;; esac

command -v go >/dev/null 2>&1 || { echo "SKIP: go toolchain not found"; exit 77; }
if ! (cd "$HERE/gotools" && go build -o "$TOOLS" .) >"$WORK/go-build.log" 2>&1; then
    cat "$WORK/go-build.log"
    echo "SKIP: cannot build tests/gotools (offline without a module cache?)"
    exit 77
fi

GRPC_PORT=$("$TOOLS" free-port)
HTTP_PORT=$("$TOOLS" free-port)

# start_gateway <名字> <OIH_IOT_MANAGER_ADDR 的取值> [其他环境变量赋值…]
# 在 $WORK/<名字> 下运行网关（配置文件已存在则沿用）。代理与证书相关的环境变量先清空，再按参数设置。
# 日志是追加的：记下启动前的长度，wait_log 只看这次进程写出的内容。否则第二次启动会立刻
# 匹配到上一轮的“Grpc 监听端口”，ASan 下进程还没绑上端口，探测就会 connection refused。
LOG_MARK=0
start_gateway() {
    name=$1
    manager=$2
    shift 2
    dir=$WORK/$name
    mkdir -p "$dir"
    if [ ! -f "$dir/gw.yaml" ]; then
        printf 'gatewayuuid: 11111111-2222-4333-8444-555555555555\nlogconfig:\n    enablestdout: true\n    logfilepath: ""\nhttp_service_port: %s\nloginwithtokenmap: {}\n' "$HTTP_PORT" >"$dir/gw.yaml"
    fi
    LOG_MARK=0
    if [ -f "$dir/gw.log" ]; then
        LOG_MARK=$(wc -c < "$dir/gw.log" | tr -d ' ')
    fi
    (
        cd "$dir" || exit 1
        exec env -u HTTP_PROXY -u http_proxy -u HTTPS_PROXY -u https_proxy -u NO_PROXY -u no_proxy -u ALL_PROXY \
            -u all_proxy -u SSL_CERT_FILE -u SSL_CERT_DIR -u GatewayLoginToken -u GatewayConfigFilePath \
            "OIH_IOT_MANAGER_ADDR=$manager" "$@" "$GW" -c "$dir/gw.yaml" --grpc-port "$GRPC_PORT" >>"$dir/gw.log" 2>&1
    ) &
    GW_PID=$!
    GW_DIR=$dir
}

# wait_log <秒> <模式>：等待本次启动之后的日志里出现模式
wait_log() {
    i=0
    while [ $i -lt $(($1 * 10)) ]; do
        if [ -f "$GW_DIR/gw.log" ] && tail -c +$((LOG_MARK + 1)) "$GW_DIR/gw.log" | grep -q -- "$2"; then
            return 0
        fi
        kill -0 "$GW_PID" 2>/dev/null || return 1
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

# 停止网关：必须正常退出，且日志里没有 sanitizer 报告
stop_gateway() {
    kill -TERM "$GW_PID" 2>/dev/null
    wait "$GW_PID"
    status=$?
    GW_PID=""
    [ $status -eq 0 ] || fail "gateway exited with status $status"
    if grep -qE "Sanitizer|runtime error:" "$GW_DIR/gw.log"; then
        fail "sanitizer report in $GW_DIR/gw.log"
    fi
}

calls() {
    if [ -f "$1/calls" ]; then wc -l <"$1/calls" | tr -d ' '; else echo 0; fi
}

# ---------------- 1. 本地 gRPC：grpc-go 客户端 ↔ gateway-c ----------------

RUN1=6ba7b810-9dad-11d1-80b4-00c04fd430c8
TOKEN1=$("$TOOLS" token -run-id $RUN1 -host 127.0.0.1 -port 9)

start_gateway probe off
wait_log 10 "Grpc 监听端口" || fail "gateway did not start its gRPC service"
grep -q "关闭自动申请" "$GW_DIR/gw.log" || wait_log 5 "关闭自动申请" || fail "OIH_IOT_MANAGER_ADDR=off was not honoured"
"$TOOLS" grpc-probe -addr 127.0.0.1:"$GRPC_PORT" -expect-logged=false -token "$TOKEN1" || fail "grpc-probe (not logged in)"
grep -q "$RUN1: $TOKEN1" "$GW_DIR/gw.yaml" || fail "LoginServerByToken did not persist the token"
stop_gateway
echo "ok   local gRPC: not logged in, LoginServerByToken, token persisted"

start_gateway probe off # 同一份配置：这次启动即已登录
wait_log 10 "Grpc 监听端口" || fail "gateway did not restart"
"$TOOLS" grpc-probe -addr 127.0.0.1:"$GRPC_PORT" -expect-logged=true || fail "grpc-probe (logged in)"
stop_gateway
echo "ok   local gRPC: logged in"

if [ $HAVE_TLS != yes ]; then
    echo "note: this build has no TLS backend, auto-setup checks skipped"
    echo "PASS"
    exit 0
fi

# ---------------- 2. 首次运行自动申请凭据：gateway-c ↔ grpc-go（TLS）的假管理后端 ----------------

RUN2=0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9
MOCK=$WORK/mock
mkdir -p "$MOCK"
"$TOOLS" mock-manager -dir "$MOCK" -run-id $RUN2 -server-host 127.0.0.1 -server-port 9 >"$MOCK/mock.log" 2>&1 &
PIDS="$PIDS $!"
i=0
while [ ! -s "$MOCK/addr" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
[ -s "$MOCK/addr" ] || fail "mock-manager did not start"
MANAGER=$(cat "$MOCK/addr")

# 2a. 不信任测试 CA：证书校验失败，不发起任何调用，配置里没有 token
start_gateway untrusted "$MANAGER"
wait_log 15 "自动登录失败" || fail "expected auto-setup to fail without the test CA"
grep -q "certificate verify failed" "$GW_DIR/gw.log" || fail "expected a certificate verification error"
[ "$(calls "$MOCK")" = 0 ] || fail "manager was called despite the untrusted certificate"
grep -q "eyJ" "$GW_DIR/gw.yaml" && fail "a token was stored after a failed auto-setup"
stop_gateway
echo "ok   auto-setup: untrusted certificate is rejected"

# 2b. 信任测试 CA（SSL_CERT_FILE）：申请成功，token 落盘，打印二维码链接
start_gateway setup "$MANAGER" "SSL_CERT_FILE=$MOCK/ca.pem"
wait_log 15 "已自动申请凭据并登录: $RUN2" || fail "auto-setup did not succeed"
[ "$(calls "$MOCK")" = 1 ] || fail "expected exactly one GenerateJwtQRCodePair call, got $(calls "$MOCK")"
grep -q "$RUN2: eyJ" "$GW_DIR/gw.yaml" || fail "the issued token was not stored in the config file"
grep -q "id=$RUN2&host=127.0.0.1" "$GW_DIR/gw.log" || fail "the QR code link was not shown"
"$TOOLS" grpc-probe -addr 127.0.0.1:"$GRPC_PORT" -expect-logged=true >/dev/null || fail "gateway is not logged in after auto-setup"
stop_gateway
echo "ok   auto-setup: token issued over TLS + HTTP/2, stored and logged in"

# 2c. 配置里已有 token：不再访问管理后端
start_gateway setup "$MANAGER" "SSL_CERT_FILE=$MOCK/ca.pem"
wait_log 10 "Grpc 监听端口" || fail "gateway did not restart"
sleep 1
[ "$(calls "$MOCK")" = 1 ] || fail "manager was called although the config already has a token"
stop_gateway
[ "$(grep -c "申请网关凭据" "$GW_DIR/gw.log")" = 1 ] || fail "auto-setup ran again with a token present"
echo "ok   auto-setup: not attempted when a token is present"

# 2d. 设置了代理而代理不可达：失败，不绕过代理直连（目标域名并不存在，也不会被解析）
start_gateway badproxy manager.test.invalid:50051 HTTPS_PROXY=http://127.0.0.1:9 "SSL_CERT_FILE=$MOCK/ca.pem"
wait_log 15 "自动登录失败: proxy 127.0.0.1:9" || fail "expected the unreachable proxy to be reported"
stop_gateway
start_gateway socksproxy manager.test.invalid:50051 HTTPS_PROXY=socks5://127.0.0.1:9
wait_log 15 "自动登录失败: unsupported HTTPS_PROXY" || fail "expected the unsupported proxy scheme to be reported"
stop_gateway
[ "$(calls "$MOCK")" = 1 ] || fail "manager was called despite a broken proxy"
echo "ok   auto-setup: a broken proxy is not bypassed"

# 2e. 经 HTTP CONNECT 代理：SNI / 证书校验用的是管理后端的域名
"$TOOLS" connect-proxy -dir "$MOCK" -to "$MANAGER" >"$MOCK/proxy.log" 2>&1 &
PIDS="$PIDS $!"
i=0
while [ ! -s "$MOCK/proxy-addr" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
[ -s "$MOCK/proxy-addr" ] || fail "connect-proxy did not start"
start_gateway viaproxy manager.test.invalid:443 "HTTPS_PROXY=http://$(cat "$MOCK/proxy-addr")" "SSL_CERT_FILE=$MOCK/ca.pem"
wait_log 15 "已自动申请凭据并登录: $RUN2" || fail "auto-setup through the CONNECT proxy did not succeed"
grep -q "^manager.test.invalid:443$" "$MOCK/proxy-targets" || fail "the proxy did not see the CONNECT request"
[ "$(calls "$MOCK")" = 2 ] || fail "expected a second GenerateJwtQRCodePair call"
stop_gateway
echo "ok   auto-setup: through an HTTP CONNECT proxy"

# 2f. 管理后端返回 gRPC 错误：如实报告，不落盘
FAILING=$WORK/mock-fail
mkdir -p "$FAILING"
"$TOOLS" mock-manager -dir "$FAILING" -fail "quota exceeded" >"$FAILING/mock.log" 2>&1 &
PIDS="$PIDS $!"
i=0
while [ ! -s "$FAILING/addr" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
[ -s "$FAILING/addr" ] || fail "second mock-manager did not start"
start_gateway rpcerror "$(cat "$FAILING/addr")" "SSL_CERT_FILE=$FAILING/ca.pem"
wait_log 15 "自动登录失败: rpc error: code = 14 desc = quota exceeded" || fail "expected the gRPC status to be reported"
grep -q "eyJ" "$GW_DIR/gw.yaml" && fail "a token was stored after a failed call"
stop_gateway
echo "ok   auto-setup: gRPC errors are reported"

echo "PASS"
exit 0
