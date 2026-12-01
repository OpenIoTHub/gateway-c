# gateway-c

OpenIoTHub 网关的 C 实现，是 [`gateway-go`](../gateway-go) 的重写：线协议、配置文件、命令行与之兼容，
可以原地替换。核心只依赖 C99 和平台抽象层（`include/oih` 下的 `oih_pal.h` 等），不使用 64 位原子操作，
便于以后移植到 ESP32。协议规范见 [docs/PROTOCOL.md](../../docs/PROTOCOL.md)。

## 构建与运行

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Release
cmake --build build/gateway-c -j          # 产物：build/gateway-c/gateway-c

gateway-c                                 # 读取 ./gateway-go.yaml（不存在则创建）
gateway-c -c /etc/gateway-go/gateway-go.yaml
gateway-c -t <gateway token>              # 直接用 token 登录，不读写配置文件
gateway-c init -c ./gateway-go.yaml       # 只生成配置模板
```

| 参数 | 环境变量 | 说明 |
| --- | --- | --- |
| `-c, --config <path>` | `GatewayConfigFilePath` | 配置文件，默认 `./gateway-go.yaml`（snap 环境为 `$SNAP_USER_DATA/gateway-go.yaml`） |
| `-t, --token <token>` | `GatewayLoginToken` | 网关 token |
| — | `OIH_LOG_LEVEL` | 日志级别 `debug`/`info`/`warn`/`error`，默认 `info` |

## 编译选项

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `OIH_WITH_TLS` | `AUTO` | `ConnectSTCP`、`ConnectWss`、`CheckStatus(tls)` 的后端。`AUTO` 在本机编译时找到 OpenSSL 就启用；交叉编译时不查找 OpenSSL，需 `-DOIH_WITH_TLS=ON` 并提供目标平台的 OpenSSL 才启用。`OFF` 强制关闭 |
| `OIH_STATIC` | `OFF` | 静态链接可执行文件 |
| `OIH_BUILD_TESTS` | `ON` | 编译单元测试（`ctest`） |

## 功能对照（相对 gateway-go）

| 功能 | 状态 | 备注 |
| --- | --- | --- |
| 登录、断线重连、多服务器 | ✅ | |
| 工作连接（`RequestNewWorkConn` / `GatewayWorkConn`） | ✅ | |
| `ConnectTCP` / `ConnectUDP` | ✅ | 拨号失败会关闭流 |
| `ConnectSTCP` | ✅ | 需要 OpenSSL 后端 |
| `ConnectWs` / `ConnectWss` | ✅ | `wss` 需要 OpenSSL 后端 |
| `ConnectSSH` | ❌ | 未实现（收到后关闭流） |
| `ConnectSerialPort` | ✅ | POSIX 与 Windows；支持波特率、数据位、停止位、校验、RTS/CTS、读超时，RS485 相关选项未实现 |
| `NewSubSession`、`Ping`、`CheckStatusRequest` | ✅ | |
| P2P（`ReqNewP2PCtrlAsServer` / `AsClient`） | ✅ | KCP + FEC(10,3)，Reed-Solomon 编码与恢复均为自实现 |
| `mDNSFind` | ✅ | 真实网络浏览，并入本机注册的服务 |
| `scanPort` | ✅ | |
| `GetSystemStatus` | ✅ | |
| `ListenMulticastUDP` | ✅ | |
| `GetIPv6Addr` | ✅ | 仅回连方向 |
| IPv6 直连监听 | ❌ | 未实现 |
| `tap` / `tun` | ❌ | 未实现（收到后关闭流） |
| `DeleteGatewayJwt` | ✅ | 删除本地凭据、应答 `OK`、断开该服务器（Go 版为空实现） |
| 终端二维码、内置 HTTP 页面（默认 34323） | ✅ | `/` 为页面，`/DisplayQrHandler` 返回 SVG |
| 本地 gRPC `GatewayLoginManager`（55443） | ❌ | 未实现 |
| mDNS 通告 `_openiothub-gateway._tcp` | ❌ | 未实现（本地 HTTP 服务只登记在 `mDNSFind` 的结果里，不对外广播） |
| 首次运行自动向云端申请凭据 | ❌ | 未实现，凭据通过 `-t` 或配置文件提供 |

## 与 gateway-go 的差异

- **拨号失败会关闭流**。Go 版在 `ConnectTCP` 等拨号失败时不关流，访问端只能等自己的超时。
- **`scanPort` 正常返回结果**。Go 版的实现在扫描结束时死锁。
- **`DeleteGatewayJwt` 会真正删除凭据并断开连接**。Go 版收到后不做任何事。
- 没有本地 gRPC 服务，也不在局域网广播自己的 mDNS 记录。
- IPv6 只实现了 `GetIPv6Addr` 的回连，没有入站监听。
- 交叉编译且 `OIH_WITH_TLS=AUTO` 时不含 TLS，`ConnectSTCP` / `ConnectWss` 不可用。

## 目标平台

平台相关代码集中在 `src/platform/posix` 与 `src/platform/win32`。已在本工作区实际验证的构建
（这些交叉构建按 `AUTO` 配置，因此不含 TLS）：

| 目标 | 构建方式 | 结果 |
| --- | --- | --- |
| 本机（darwin arm64） | 默认配置，OpenSSL 后端 | 通过 |
| Windows x86_64、i686 | MinGW（`x86_64-w64-mingw32-gcc`、`i686-w64-mingw32-gcc`） | 通过 |
| Linux x86_64、aarch64（musl，静态链接） | `cmake/toolchain-musl-clang.cmake`，clang + lld | 通过 |
| Android arm64-v8a、armeabi-v7a（android-24） | Android NDK 工具链 | 通过 |

```bash
# Windows x86_64
cmake -S gateway/gateway-c -B build/gateway-c-mingw64 -DCMAKE_SYSTEM_NAME=Windows \
      -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
cmake --build build/gateway-c-mingw64 -j

# 静态链接的 musl Linux（musl 工具链的 gcc 无法在本机运行时，改用 clang + lld）
cmake -S gateway/gateway-c -B build/gateway-c-musl \
      -DCMAKE_TOOLCHAIN_FILE=gateway/gateway-c/cmake/toolchain-musl-clang.cmake \
      -DOIH_MUSL_TRIPLE=x86_64-linux-musl -DOIH_MUSL_PREFIX=/usr/local \
      -DOIH_CLANG=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang \
      -DOIH_STATIC=ON
cmake --build build/gateway-c-musl -j

# Android
cmake -S gateway/gateway-c -B build/gateway-c-android-arm64-v8a \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24
cmake --build build/gateway-c-android-arm64-v8a -j
```

ESP32：核心与平台抽象层的划分就是为这个目标准备的，但 ESP-IDF 固件还没有实现。
`reference/espgateway` 是一个已在真机验证过的独立移植，可以参考它的平台层写法。

## 测试

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Debug
cmake --build build/gateway-c -j
ctest --test-dir build/gateway-c --output-on-failure

tests/interop/run.sh -server go -gateway c     # 与 Go 服务器的端到端互操作测试
tests/interop/run.sh -server rs -gateway c     # 与 Rust 服务器
```

本机 `ctest` 9 项全部通过，AddressSanitizer 与 ThreadSanitizer 构建同样全部通过。
互操作测试中，对 server-go 为 24 通过、4 跳过（`stcp.public` 需要指定目标，
`server.tls_login` 与 `server.https_proxy` 是 server-go 的既有限制，`gateway.local_grpc` 本实现不提供），
对 server-rs 为 26 通过、2 跳过；指定 `OIH_STCP_TARGET` 后 `stcp.public` 也通过。
