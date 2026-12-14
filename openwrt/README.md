# OpenWrt packaging for gateway-c

[简体中文](README.zh-CN.md)

Two packages, one for each of OpenWrt's two official feeds:

| Directory | Package | To be submitted to | Contents |
| --- | --- | --- | --- |
| `gateway-c/` | `gateway-c` | `net/gateway-c` in [openwrt/packages](https://github.com/openwrt/packages) | the gateway program, the procd init script, and the UCI config |
| `luci-app-gateway-c/` | `luci-app-gateway-c` | `applications/luci-app-gateway-c` in [openwrt/luci](https://github.com/openwrt/luci) | the admin page "Services → OpenIoTHub" |

The UI package is not in openwrt/packages: OpenWrt's LuCI applications all live in the openwrt/luci repository.
Packages from both repositories show up in the same package feed, and installing `luci-app-gateway-c` pulls in `gateway-c` automatically.

## After it is installed

- The service is enabled by default. On first start it asks the manager backend for a gateway identity (it needs to be able to reach the Internet; if the Internet is not up yet at boot it retries on its own,
  doubling the interval from 10 seconds, up to about 5 minutes). Once it has one, it logs in to the server.
- The "Services → OpenIoTHub" page in the admin UI shows: running status, the connection to the server, the gateway ID, the **QR code to add this gateway**, the access log,
  and settings. Scan this QR code with the app to add the gateway to the account.
- "Reset gateway identity" deletes `/etc/gateway-c/gateway-c.yaml` (the identity and the login credentials) and restarts the service. The gateway then requests a new identity and a new QR code.

## Configuration

`/etc/config/gateway-c`:

| Option | Default | Description |
| --- | --- | --- |
| `enabled` | `1` | whether to start |
| `http_port` | `34323` | port of the gateway's built-in page (QR code, access log, `/api/status`) |
| `http_lan` | `0` | `0`: the built-in page listens only on `127.0.0.1`, and the contents are shown through LuCI; `1`: listen on every address (the page has no login protection) |
| `grpc_port` | `55443` | local gRPC port. On the LAN, the app discovers and adds the gateway through it |
| `ipv6_listen` | `0` | IPv6 direct-connect listening. This entry has no authentication, and it also has to be allowed in the firewall |
| `log_level` | `info` | `debug` / `info` / `warn` / `error`. Logs go to the system log (`logread -e gateway-c`) |
| `disabled` (list) | empty | capability ids to turn off, such as `ssh`, `serial`, `tap`, `tun` |

The identity (uuid) and the login token are written by the gateway itself in `/etc/gateway-c/gateway-c.yaml`, in the same format as gateway-go's
`gateway-go.yaml`. They are kept across sysupgrade (`/lib/upgrade/keep.d/gateway-c`).
To keep using an existing gateway-go identity, stop gateway-go and copy `/etc/gateway-go/gateway-go.yaml` to this file.
gateway-c and gateway-go use the same ports by default (34323 / 55443). Do not run both at once.

The `tap` / `tun` capabilities need `kmod-tun`. If it is not installed, those requests fail. Other functions are unaffected.

## How the UI gets its data

The browser does not talk to the gateway directly. The LuCI page calls the rpcd plugin `luci.gateway-c`
(`/usr/libexec/rpcd/luci.gateway-c`) through ubus. The plugin uses `uclient-fetch` to read
`/api/status?qr=1` and `/api/access-log?limit=50` from the gateway on the loopback, and passes them to the page unchanged. The QR code and the access log are therefore protected by LuCI's login and ACL,
and there is no mixed-content problem when LuCI is on HTTPS. The page inserts strings from the access log only as text. The QR code is an SVG inside an `<img>`.

## Local build

In an OpenWrt source tree or SDK, use these two directories as one local feed:

```bash
# feeds.conf
src-link oih /path/to/OIH/gateway/gateway-c/openwrt

./scripts/feeds update oih && ./scripts/feeds install gateway-c luci-app-gateway-c
# Use the local source instead of the commit pinned in the Makefile. USE_SOURCE_DIR points at the repository root. The whole directory is copied into the build directory,
# so it is best to point it at a clean checkout (a git worktree / a fresh clone), not one that carries build/, target/, or node_modules/
make package/gateway-c/compile USE_SOURCE_DIR=/path/to/OIH V=s
make package/luci-app-gateway-c/compile V=s
```

When `luci-app-gateway-c/Makefile` is inside the luci repository it references `../../luci.mk`. When it is a feed on its own it references the installed luci feed
(`feeds/luci/luci.mk`).

## Before submitting to the official feeds

- **The source URL has to be public.** `gateway-c/Makefile` fetches one commit of `https://github.com/OpenIoTHub/OIH.git` over git
  (it compiles only `gateway/gateway-c` inside it, and does not fetch submodules). This repository is not public right now, so the official build machines cannot fetch it.
  Either make it public, or publish gateway-c as its own repository or release package and then change `PKG_SOURCE_URL` (and drop `CMAKE_SOURCE_SUBDIR`).
- **License.** The source repository does not yet have a LICENSE file. `PKG_LICENSE` / `PKG_LICENSE_FILES` in `gateway-c/Makefile` are left empty, to be filled in.
  When `luci-app-gateway-c` does not set them, it takes luci.mk's default of Apache-2.0 (what the luci repository requires).
- **`PKG_MIRROR_HASH`** is currently `skip`. A feed of your own can use that; the official feeds will not accept it. After the commit is fixed, generate it in an OpenWrt tree with
  `make package/gateway-c/check FIXUP=1`.
- On each release, update `PKG_VERSION` / `PKG_SOURCE_VERSION` (the same as `OIH_GATEWAY_VERSION` in `include/oih/oih_config.h`).
- Translations: `po/templates/gateway-c.pot` is generated by the luci repository's `build/i18n-scan.pl`. English is the source text, and Simplified Chinese, Traditional Chinese, Japanese, and Korean are also included. LuCI follows the system language and shows English when there is no matching translation.

## Verification status (2026-12-03)

- The gateway-side changes (`--http-port` / `--http-addr` / `--disable` / `--quiet`, `/api/status`, and retries of the credential request)
  passed `ctest` on darwin arm64, and cross-compiled with musl (aarch64 and x86_64, statically linked, without TLS / SSH).
- The LuCI page was rendered in a browser with the real `luci.js` / `form.js` / `ui.js` from the openwrt/luci repository and the bootstrap theme.
  ubus was answered by a local fake service. The `luci.gateway-c` replies came from a gateway-c that was really running, plus this directory's rpcd script
  (with stand-ins for `/lib/functions.sh` and `uclient-fetch`): not registered, registered and showing the QR code, not running, the access log (including a target that contains HTML),
  saving settings (`disabled` stored as a list), and reset were all walked through.
- The init script was checked with `sh -n`, and was run, with stand-ins for the procd / UCI functions, through the default config, a custom config (including an illegal port and an illegal capability id), and the disabled case.
- **It was not actually built in the OpenWrt SDK, and it was not installed and run on an OpenWrt device** (this machine has no usable Linux build environment).
  The two Makefiles, linking with OpenSSL / libssh2, actually running under procd, and how the rpcd plugin behaves on real hardware all still need to be verified.
