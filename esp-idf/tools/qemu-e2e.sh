#!/usr/bin/env bash
# 端到端测试：QEMU 里运行的固件 ←→ 本机的 server-rs ←→ 访问端测试程序 oih-access。
#
#   宿主机                                        QEMU（用户态网络，宿主机 = 10.0.2.2）
#   ┌───────────┐  OpenIoTHubLogin  ┌──────────┐  GatewayLogin / 工作连接  ┌───────────────┐
#   │ oih-access├──────────────────►│ server-rs│◄─────────────────────────┤ 固件 gateway-c │
#   └───────────┘   127.0.0.1       └──────────┘        10.0.2.2          └──────┬────────┘
#   ┌───────────┐                                                               │ ConnectTCP/UDP…
#   │ oih-echo  │◄──────────────────────────────────────────────────────────────┘ 10.0.2.2
#   └───────────┘
#
# 流程：构建 QEMU 测试固件（sdkconfig.defaults.qemu：以太网代替 Wi-Fi）→ 启动 server-rs 与 oih-echo
#       → 启动 QEMU → 经内置网页 POST /token 写入网关 token（存进 NVS）→ 运行 oih-access。
#
# 用法：
#   tools/qemu-e2e.sh [oih-access 的参数…]         例如  tools/qemu-e2e.sh -only '^tcp\.'
#
# 环境变量：
#   OIH_QEMU_TARGET     芯片，缺省 esp32c3（QEMU 还支持 esp32、esp32s3）
#   OIH_BIN             server-rs / oih-access / oih-echo / oih-token 所在目录，缺省 <工作区>/build/bin
#   OIH_QEMU_PORT_BASE  server-rs 使用的端口段起点（占用 base..base+4），缺省 46320
#   OIH_QEMU_WEB_PORT   固件内置网页映射到宿主机的端口，缺省 base+8
#   OIH_QEMU_MDNS_PORT  固件的 mDNS 端口（UDP 5353）映射到宿主机的端口，缺省 base+9
#   OIH_QEMU_WORK       日志与临时文件目录，缺省 <构建目录>/e2e
#   OIH_QEMU_KEEP=1     测试结束后不退出，保持 QEMU 与 server-rs 运行（Ctrl-C 结束）
#   OIH_QEMU_REUSE_FLASH=1  沿用上次的 Flash 镜像（NVS 里已有 token），不再经网页写入
#   OIH_QEMU_SKIP_BUILD=1   不重新构建固件
#   OIH_QEMU_EXTRA_ARGS     追加给 QEMU 的参数，例如 "-gdb tcp:127.0.0.1:3333"
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
PROJ=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$PROJ/../../.." && pwd)
BIN=${OIH_BIN:-$ROOT/build/bin}
TARGET=${OIH_QEMU_TARGET:-esp32c3}
BUILD=$PROJ/build-qemu-$TARGET
WORK=${OIH_QEMU_WORK:-$BUILD/e2e}
BASE=${OIH_QEMU_PORT_BASE:-46320}
WEB_PORT=${OIH_QEMU_WEB_PORT:-$((BASE + 8))}
MDNS_PORT=${OIH_QEMU_MDNS_PORT:-$((BASE + 9))}
LOGIN_KEY=qemu-e2e-login-key
RUN_ID=5e0c1b7e-3c1f-4f9c-8b57-0d7a8e2a9c11

for tool in server-rs oih-access oih-echo oih-token; do
    [ -x "$BIN/$tool" ] || { echo "缺少 $BIN/${tool}（先在工作区根目录 make build-go build-rust）" >&2; exit 2; }
done

# shellcheck source=/dev/null
. "$HERE/idf-env.sh"
mkdir -p "$WORK"

# ESP-IDF v5.5.3 固定的 QEMU（esp_develop_9.2.2_20250817）在 esp32c3 上会丢中断：临界区里接走本该被
# 阈值挡住的中断，或停在 WFI 里叫不醒，大流量时几秒就卡死。esp_develop_9.2.2_20260417 起修了。
# 装了更新的版本（~/.espressif/tools/qemu-<架构>/<版本>/qemu/bin）就用最新的那个。
case "$TARGET" in
    esp32|esp32s2|esp32s3) QEMU_ARCH=xtensa ;;
    *) QEMU_ARCH=riscv32 ;;
esac
if [ -z "${OIH_QEMU_BIN_DIR:-}" ]; then
    OIH_QEMU_BIN_DIR=$(ls -d "$HOME/.espressif/tools/qemu-$QEMU_ARCH"/*/qemu/bin 2>/dev/null | sort | tail -n 1)
fi
if [ -n "$OIH_QEMU_BIN_DIR" ]; then
    export PATH="$OIH_QEMU_BIN_DIR:$PATH"
fi
QEMU_VERSION=$("qemu-system-$QEMU_ARCH" --version 2>/dev/null | sed -n 's/.*(\(esp_develop_[^)]*\)).*/\1/p')
echo "==> QEMU：${QEMU_VERSION:-没找到 qemu-system-$QEMU_ARCH}"
if [ "$QEMU_ARCH" = riscv32 ] && [[ "${QEMU_VERSION:-}" < esp_develop_9.2.2_20260417 ]]; then
    echo "警告：这个版本的 QEMU 在 esp32c3 上会丢中断，大流量用例会让固件卡死。" >&2
    echo "      从 https://github.com/espressif/qemu/releases 装 esp_develop_9.2.2_20260417 或更新的版本，" >&2
    echo "      解压到 ~/.espressif/tools/qemu-riscv32/<版本>/ 下（或用 OIH_QEMU_BIN_DIR 指定）。" >&2
fi

PIDS=()
cleanup() {
    local pid
    for pid in "${PIDS[@]:-}"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
    done
    # idf.py qemu 的子进程（被 gdb 停住时不响应 SIGTERM，所以再补一次 SIGKILL）
    pkill -f "qemu_flash.bin.*hostfwd=tcp:127.0.0.1:$WEB_PORT" 2>/dev/null || true
    sleep 0.3
    pkill -9 -f "qemu_flash.bin.*hostfwd=tcp:127.0.0.1:$WEB_PORT" 2>/dev/null || true
    wait 2>/dev/null || true
}
trap cleanup EXIT

# 不经 HTTP 代理访问本机；server-rs 启动时会联系线上管理后端，这里让它立即失败（不打扰线上服务）
unset HTTP_PROXY http_proxy ALL_PROXY all_proxy
export NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost

wait_tcp() { # host port seconds
    local i
    for i in $(seq 1 $(($3 * 10))); do
        if (exec 3<>"/dev/tcp/$1/$2") 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

# ---- 1. 固件 ----
if [ -z "${OIH_QEMU_SKIP_BUILD:-}" ]; then
    echo "==> 构建 QEMU 测试固件（${TARGET}）"
    DEFAULTS="sdkconfig.defaults"
    if [ -f "$PROJ/sdkconfig.defaults.$TARGET" ]; then
        DEFAULTS="$DEFAULTS;sdkconfig.defaults.$TARGET"
    fi
    case "$TARGET" in
        # esp32s2 没有蓝牙控制器。esp32p4 的发布构建不附带蓝牙。
        esp32s3|esp32s31|esp32c3|esp32c6|esp32c61|esp32c5) DEFAULTS="$DEFAULTS;sdkconfig.defaults.ble" ;;
    esac
    case "$TARGET" in
        esp32|esp32s2|esp32s3|esp32s31|esp32c5|esp32c61|esp32p4)
            DEFAULTS="$DEFAULTS;sdkconfig.defaults.psram"
            ;;
    esac
    # qemu 文件在最后，把蓝牙和外置 PSRAM 关掉
    DEFAULTS="$DEFAULTS;sdkconfig.defaults.qemu"
    # SDKCONFIG_DEFAULTS 只在生成 sdkconfig 时用一次：默认值改过就重新生成，否则一直按旧值构建
    if [ -f "$BUILD/sdkconfig" ]; then
        IFS=';' read -r -a defaults_files <<<"$DEFAULTS"
        for f in "${defaults_files[@]}"; do
            if [ "$PROJ/$f" -nt "$BUILD/sdkconfig" ]; then
                echo "    $f 比 $BUILD/sdkconfig 新，重新生成 sdkconfig"
                rm -f "$BUILD/sdkconfig"
                break
            fi
        done
    fi
    (cd "$PROJ" && idf.py -B "$BUILD" -D IDF_TARGET="$TARGET" -D SDKCONFIG="$BUILD/sdkconfig" \
        -D "SDKCONFIG_DEFAULTS=$DEFAULTS" build) >"$WORK/build.log" 2>&1 ||
        { tail -n 40 "$WORK/build.log"; echo "固件构建失败，完整日志：$WORK/build.log" >&2; exit 1; }
fi
if [ -z "${OIH_QEMU_REUSE_FLASH:-}" ]; then
    rm -f "$BUILD/qemu_flash.bin" # idf.py qemu 会重新生成：NVS 为空，相当于一台新设备
fi

# ---- 2. 服务器 ----
# 证书路径留空时 server-rs 走 ACME，在 127.0.0.1 上拿不到证书，TLS 登录就测不了。访问端不校验证书。
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 -subj /CN=127.0.0.1 \
    -keyout "$WORK/key.pem" -out "$WORK/cert.pem" >/dev/null 2>&1 ||
    { echo "openssl 生成测试证书失败" >&2; exit 1; }
cat >"$WORK/server.yaml" <<EOF
server_uuid: 7c1d7a52-5b4c-4d7e-9f0a-3f6b1c2d3e4f
my_public_ip_or_domian: 127.0.0.1
logconfig:
  enablestdout: true
  logfilepath: ""
common:
  bind_addr: 0.0.0.0
  tcp_port: $BASE
  kcp_port: $BASE
  udp_p2p_port: $((BASE + 1))
  kcp_p2p_port: $((BASE + 2))
  tls_port: $((BASE + 1))
  grpc_port: $((BASE + 2))
  http_port: $((BASE + 3))
  https_port: $((BASE + 4))
security:
  login_key: $LOGIN_KEY
  tls_Cert_file_path: $WORK/cert.pem
  tls_key_file_path: $WORK/key.pem
  https_cert_file_path: $WORK/cert.pem
  https_key_file_path: $WORK/key.pem
redisconfig:
  enabled: false
  network: tcp
  address: 127.0.0.1:6379
  database: 0
  needAuth: false
  password: ""
EOF
echo "==> 启动 server-rs（TCP ${BASE}）"
(cd "$WORK" && HTTPS_PROXY=http://127.0.0.1:9 exec "$BIN/server-rs" -c server.yaml) >"$WORK/server.log" 2>&1 &
PIDS+=($!)
wait_tcp 127.0.0.1 "$BASE" 15 || { cat "$WORK/server.log"; echo "server-rs 没有监听 $BASE" >&2; exit 1; }

# ---- 3. 回显目标 ----
"$BIN/oih-echo" >"$WORK/echo.ports" 2>"$WORK/echo.log" &
PIDS+=($!)
for _ in $(seq 1 50); do
    grep -q '^ready$' "$WORK/echo.ports" 2>/dev/null && break
    sleep 0.1
done
echo_port() { sed -n "s/^$1=//p" "$WORK/echo.ports"; }

# ---- 4. token：同一个 RunId 的一对。网关 token 里的服务器地址是 QEMU 看到的宿主机（10.0.2.2），
#         访问端 token 里是 127.0.0.1 ----
mint() { # host kind
    "$BIN/oih-token" -runid "$RUN_ID" -host "$1" -key "$LOGIN_KEY" -tcp "$BASE" -kcp "$BASE" \
        -tls $((BASE + 1)) -udpapi $((BASE + 1)) -kcpapi $((BASE + 2)) -grpc $((BASE + 2)) | sed -n "s/^$2=//p"
}
GATEWAY_TOKEN=$(mint 10.0.2.2 gateway)
ACCESS_TOKEN=$(mint 127.0.0.1 openiothub)

# ---- 5. QEMU ----
echo "==> 启动 QEMU（串口日志：$WORK/serial.log；内置网页：http://127.0.0.1:$WEB_PORT/）"
(cd "$PROJ" && exec idf.py -B "$BUILD" qemu --qemu-extra-args \
    "-nic user,model=open_eth,hostfwd=tcp:127.0.0.1:$WEB_PORT-:34323,hostfwd=udp:127.0.0.1:$MDNS_PORT-:5353 ${OIH_QEMU_EXTRA_ARGS:-}") \
    >"$WORK/serial.log" 2>&1 </dev/null &
PIDS+=($!)
wait_tcp 127.0.0.1 "$WEB_PORT" 60 || { tail -n 40 "$WORK/serial.log"; echo "固件的内置网页没有起来" >&2; exit 1; }
for _ in $(seq 1 100); do # 端口转发在固件开始监听之前就能连上：等到 /status 真正应答
    curl -fsS -m 2 "http://127.0.0.1:$WEB_PORT/status" >/dev/null 2>&1 && break
    sleep 0.2
done

if [ -z "${OIH_QEMU_REUSE_FLASH:-}" ]; then
    echo "==> 经内置网页写入网关 token（POST /token → NVS）"
    curl -fsS -m 10 -X POST --data-binary "$GATEWAY_TOKEN" "http://127.0.0.1:$WEB_PORT/token" || {
        echo; echo "写入 token 失败" >&2; exit 1; }
    echo
fi

# ---- 6. 访问端用例 ----
echo "==> 运行 oih-access"
set +e
# 用户态网络里宿主机是 10.0.2.2 / fec0::2，发过去的连接和报文落到宿主机的 127.0.0.1 / ::1。
# 仿真的芯片都没有外置 PSRAM：每个会话最多 8 条流，片内内存只够一两条同时转发，并发用例按这个调小。
OIH_TOKEN=$ACCESS_TOKEN OIH_GATEWAY_TOKEN=$GATEWAY_TOKEN OIH_LOGIN_KEY=$LOGIN_KEY \
    OIH_TARGET_HOST=10.0.2.2 OIH_TARGET_HOST6=fec0::2 \
    OIH_CONCURRENT_STREAMS=${OIH_CONCURRENT_STREAMS:-2} \
    OIH_ECHO_TCP=$(echo_port tcp) OIH_ECHO_UDP=$(echo_port udp) \
    OIH_ECHO_BANNER=$(echo_port banner) OIH_ECHO_HTTP=$(echo_port http) \
    OIH_SERVER_HTTP=$((BASE + 3)) \
    "$BIN/oih-access" "$@"
RC=$?
set -e

echo "==> 固件状态（GET /status）"
curl -fsS -m 5 "http://127.0.0.1:$WEB_PORT/status" || true
echo
echo "==> 串口日志中的告警与错误"
grep -aE '^(E|W) \(' "$WORK/serial.log" | grep -avE 'esp_eth|eth_set_mac_filter|multicast filter' | tail -n 20 || true

if [ -n "${OIH_QEMU_KEEP:-}" ]; then
    echo "==> 保持运行中（Ctrl-C 结束）。网关 token：$WORK/gateway.token，访问端 token：$WORK/access.token"
    printf '%s\n' "$GATEWAY_TOKEN" >"$WORK/gateway.token"
    printf '%s\n' "$ACCESS_TOKEN" >"$WORK/access.token"
    wait
fi
exit $RC
