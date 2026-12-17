# gateway-c 的 OpenWrt 打包

[English](README.md)

两个包，分别对应 OpenWrt 的两个官方源：

| 目录 | 包名 | 将来提交到 | 内容 |
| --- | --- | --- | --- |
| `gateway-c/` | `gateway-c` | [openwrt/packages](https://github.com/openwrt/packages) 的 `net/gateway-c` | 网关程序、procd 启动脚本、UCI 配置 |
| `luci-app-gateway-c/` | `luci-app-gateway-c` | [openwrt/luci](https://github.com/openwrt/luci) 的 `applications/luci-app-gateway-c` | 后台页面「服务 → OpenIoTHub」 |

界面包不在 openwrt/packages 里：OpenWrt 的 LuCI 应用统一放在 openwrt/luci 仓库，
两个仓库的包都会出现在同一个软件源里，用户装 `luci-app-gateway-c` 时会自动带上 `gateway-c`。

## 装上之后

- 服务默认启用。首次启动时向管理后端申请一个网关身份（需要能访问外网；开机时外网还没通会自动重试，
  间隔从 10 秒起逐次加倍，最长约 5 分钟），申请到后登录服务器。
- 后台「服务 → OpenIoTHub」页面显示：运行状态、与服务器的连接、网关 ID、**添加网关的二维码**、访问日志，
  以及设置。用 App 扫这个二维码就把网关加到账号里。
- 「重置网关身份」删除 `/etc/gateway-c/gateway-c.yaml`（身份与登录凭据）并重启服务，网关会申请新的身份和二维码。

## 配置

`/etc/config/gateway-c`：

| 选项 | 缺省 | 说明 |
| --- | --- | --- |
| `enabled` | `1` | 是否启动 |
| `http_port` | `34323` | 网关内置页面（二维码、访问日志、`/api/status`）的端口 |
| `http_lan` | `0` | `0`：内置页面只监听 `127.0.0.1`，内容经 LuCI 展示；`1`：监听全部地址（页面没有登录保护） |
| `grpc_port` | `55443` | 本地 gRPC 端口，App 在局域网内靠它发现并添加网关 |
| `ipv6_listen` | `0` | IPv6 直连监听。这个入口没有认证，另需在防火墙放行 |
| `log_level` | `info` | `debug` / `info` / `warn` / `error`，日志进系统日志（`logread -e gateway-c`） |
| `disabled`（list） | 空 | 关掉的能力 id，如 `ssh`、`serial`、`tap`、`tun` |

身份（uuid）与登录 token 由网关自己写在 `/etc/gateway-c/gateway-c.yaml`，格式与 gateway-go 的
`gateway-go.yaml` 相同；sysupgrade 时保留（`/lib/upgrade/keep.d/gateway-c`）。
要沿用原来 gateway-go 的身份，停掉 gateway-go 后把 `/etc/gateway-go/gateway-go.yaml` 复制成这个文件即可。
两个包缺省用同样的端口（34323 / 55443），不要同时运行。

`tap` / `tun` 能力需要 `kmod-tun`，没有装时对应的请求会失败，其他功能不受影响。

## 界面怎么拿到数据

浏览器不直接访问网关。LuCI 页面经 ubus 调 rpcd 插件 `luci.gateway-c`
（`/usr/libexec/rpcd/luci.gateway-c`），插件用 `uclient-fetch` 读网关在回环上的
`/api/status?qr=1` 与 `/api/access-log?limit=50`，原样转给页面。所以二维码和访问日志受 LuCI 的登录与 ACL 保护，
LuCI 走 HTTPS 时也没有混合内容的问题。页面把访问日志里的字符串只当文本插入，二维码是 `<img>` 里的 SVG。

## 预编译包下载与安装

公开仓库 [OpenIoTHub/gateway-c](https://github.com/OpenIoTHub/gateway-c) 的 GitHub Actions（`.github/workflows/openwrt.yml`）会自动为以下官方 OpenWrt 发行分支的全部 CPU 架构分别编译并发布软件包到 [GitHub Releases](https://github.com/OpenIoTHub/gateway-c/releases)：

- OpenWrt `21.02` / `22.03` / `23.05` / `24.10`：opkg 格式（`.ipk`）
- OpenWrt `25.12`：apk 格式（`.apk`）

产物命名均包含 OpenWrt 版本与 CPU 架构（例如 `gateway-c_0.1.0-r1_openwrt-24.10_aarch64_cortex-a53.ipk`），另有架构无关的 `luci-app-gateway-c` 与多语言翻译包（`zh-cn` / `zh-tw` / `ja` / `ko`）。

```sh
# 1. 查看路由器的 OpenWrt 版本与架构
cat /etc/openwrt_release
opkg print-architecture   # OpenWrt 21.02 - 24.10
apk --print-arch          # OpenWrt 25.12+

# 2. 下载对应的软件包后安装（OpenWrt 21.02 - 24.10）
opkg update
opkg install gateway-c_*_openwrt-<版本>_<架构>.ipk luci-app-gateway-c_*_openwrt-<版本>_all.ipk
opkg install luci-i18n-gateway-c-zh-cn_*_openwrt-<版本>_all.ipk   # 可选：简体中文界面

# OpenWrt 25.12+
apk update
apk add --allow-untrusted gateway-c_*_openwrt-25.12_<架构>.apk luci-app-gateway-c_*_openwrt-25.12_all.apk
apk add --allow-untrusted luci-i18n-gateway-c-zh-cn_*_openwrt-25.12_all.apk
```

支持的 OpenWrt 版本与架构矩阵维护在 `openwrt/tools/targets.json`。

## 本地构建

可以用官方 SDK 容器直接本地构建：

```bash
docker run --rm \
  -v /path/to/gateway-c:/src:ro \
  -v "$(pwd)/dist:/out" \
  -e OPENWRT_SERIES=24.10 \
  -e OPENWRT_ARCH=x86_64 \
  -e BUILD_LUCI=1 \
  ghcr.io/openwrt/sdk:x86_64-24.10.8 \
  bash /src/openwrt/tools/build-sdk.sh
```

也可以在 OpenWrt 源码树或 SDK 里把这两个目录当作本地 feed：

```bash
# feeds.conf
src-link oih /path/to/gateway-c/openwrt

./scripts/feeds update oih && ./scripts/feeds install gateway-c luci-app-gateway-c
# 用本地源码而不是 Makefile 里钉住的提交。USE_SOURCE_DIR 指向 gateway-c 源码根目录（CMakeLists.txt 所在目录），
# 最好指向一份干净的检出，不要带着 build/ 等目录
make package/gateway-c/compile USE_SOURCE_DIR=/path/to/gateway-c V=s
make package/luci-app-gateway-c/compile V=s
```

`luci-app-gateway-c/Makefile` 在 luci 仓库里时引用 `../../luci.mk`，单独作为 feed 时引用已安装的 luci feed
（`feeds/luci/luci.mk`）。

## 提交到官方源之前

- **源码地址**：`gateway-c/Makefile` 已改为指向公开仓库 `https://github.com/OpenIoTHub/gateway-c.git`。
- **许可证**。源码仓库里还没有 LICENSE 文件，`gateway-c/Makefile` 里的 `PKG_LICENSE` / `PKG_LICENSE_FILES` 留空待填；
  `luci-app-gateway-c` 没写时取 luci.mk 的缺省值 Apache-2.0（luci 仓库的要求）。
- **`PKG_MIRROR_HASH`** 现在是 `skip`，自己的 feed 可以用，官方不接受。定下提交后在 OpenWrt 树里运行
  `make package/gateway-c/check FIXUP=1` 生成。
- 每次发版更新 `PKG_VERSION` / `PKG_SOURCE_VERSION`（与 `include/oih/oih_config.h` 的 `OIH_GATEWAY_VERSION` 一致）。
- 翻译：`po/templates/gateway-c.pot` 由 luci 仓库的 `build/i18n-scan.pl` 生成。英语是原文，另外附带简体中文、繁体中文、日语、韩语；LuCI 跟随系统语言，没有对应翻译时显示英语。

## 验证情况（2026-12-03）

- 网关一侧的改动（`--http-port` / `--http-addr` / `--disable` / `--quiet`、`/api/status`、申请凭据的重试）
  在 darwin arm64 上通过 `ctest`，并用 musl（aarch64、x86_64，静态链接，不含 TLS / SSH）交叉编译通过。
- LuCI 页面用 openwrt/luci 仓库里真实的 `luci.js` / `form.js` / `ui.js` 和 bootstrap 主题在浏览器里渲染过，
  ubus 由一个本地的假服务代答，其中 `luci.gateway-c` 的应答来自真实运行的 gateway-c 加上本目录的 rpcd 脚本
  （`/lib/functions.sh` 与 `uclient-fetch` 用替身）：未注册、已注册显示二维码、未运行、访问日志（含带 HTML 的目标）、
  保存设置（`disabled` 存成 list）、重置都走过。
- 启动脚本用 `sh -n` 检查，并用 procd / UCI 函数的替身跑过缺省配置、自定义配置（含不合法的端口与能力 id）和停用三种情况。
- **没有在 OpenWrt SDK 里实际构建，也没有在 OpenWrt 设备上安装运行**（本机没有可用的 Linux 构建环境）。
  两个 Makefile、与 OpenSSL / libssh2 的链接、procd 下的实际运行、rpcd 插件在真机上的表现都还需要验证。
