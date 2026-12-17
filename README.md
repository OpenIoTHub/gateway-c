# gateway-c

[简体中文](README.zh-CN.md)

A C implementation of the OpenIoTHub gateway, and a rewrite of [`gateway-go`](../gateway-go): the wire protocol, the config file, and the command line are compatible with it,
and it can replace it in place. The core depends only on C99 and the platform abstraction layer (`oih_pal.h` and the rest under `include/oih`). It does not use 64-bit atomic operations,
so that it can later be ported to the ESP32. The protocol specification is in [docs/PROTOCOL.md](../../docs/PROTOCOL.md).

**ESP32 flashing site: [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/).** Open it in Chrome or Edge, connect the board with a USB cable, and the page flashes the firmware that matches the chip. A device that is already on the network can also update from its management page against this site.

## Build and run

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Release
cmake --build build/gateway-c -j          # artifact: build/gateway-c/gateway-c

gateway-c                                 # reads ./gateway-go.yaml (creates it if it does not exist)
gateway-c -c /etc/gateway-go/gateway-go.yaml
gateway-c -t <gateway token>              # log in with the token directly; do not read or write the config file
gateway-c init -c ./gateway-go.yaml       # only generate a config template
```

| Option | Environment variable | Description |
| --- | --- | --- |
| `-c, --config <path>` | `GatewayConfigFilePath` | config file. The default is `./gateway-go.yaml` (in a snap environment, `$SNAP_USER_DATA/gateway-go.yaml`) |
| `-t, --token <token>` | `GatewayLoginToken` | gateway token |
| `--grpc-port <port>` | `GatewayGrpcPort` | port of the local gRPC server (`GatewayLoginManager`), default 55443 |
| `--http-port <port>` | — | port of the built-in HTTP page. It takes priority over `http_service_port` in the config file |
| `--http-addr <ip>` | — | the built-in HTTP page listens only on this address (for example `127.0.0.1`). If omitted, it listens on every address |
| `--disable <a,b>` | — | turn off a few more capabilities, unioned with `capabilities.disabled` in the config file. It also applies in `-t` mode |
| `--quiet` | — | do not draw the logo and the QR code on the terminal. Leave only one log line with the QR-code contents (for when output goes to the system log) |
| `--ipv6-listen` | `GatewayEnableIPv6Listen=1` | turn on the IPv6 direct-connect listener (off by default; see "Differences from gateway-go") |
| — | `OIH_PUBLIC_IPV6` | the IPv6 that `GetIPv6Addr` reports. Once a valid address is given, that address is used directly: no route probe, and the public Internet is not contacted |
| — | `OIH_IOT_MANAGER_ADDR` | the manager backend used to request credentials on first run. The default is `api.iot-manager.iothub.cloud:50051`. `off` means do not contact it |
| — | `OIH_LOG_LEVEL` | log level `debug`/`info`/`warn`/`error`, default `info` |
| — | `HTTPS_PROXY` | when requesting credentials automatically, go through HTTP CONNECT the same way grpc-go does. If the proxy is unavailable, it fails, and it does not bypass the proxy to connect directly |
| — | `SSL_CERT_FILE` | OpenSSL's default trust store reads it. Both `ConnectSTCP` and the automatic credential request use it to verify the server certificate |

`GatewayEnableIPv6Listen` turns it on when it is non-empty and is not `0` / `false`. `OIH_PUBLIC_IPV6` takes effect only when listening is on.
If it is not a valid IPv6 address, it is ignored and a warning is logged.

## OpenWrt

Under `openwrt/` are two OpenWrt packages: `gateway-c` (the program, the procd init script, and the UCI config `/etc/config/gateway-c`) and
`luci-app-gateway-c` (the admin page "Services → OpenIoTHub": running status, the QR code for adding the gateway, the access log, and settings).
`.github/workflows/openwrt.yml` in the public repository builds separate packages for each OpenWrt release series (`21.02`, `22.03`, `23.05`, `24.10` as `.ipk` and `25.12` as `.apk`) and each CPU architecture, and publishes them to [GitHub Releases](https://github.com/OpenIoTHub/gateway-c/releases).
Installation, local build steps, config options, and what still has to be filled in before submitting to the official feeds are in [openwrt/README.md](openwrt/README.md).

## ESP32 firmware and the web flasher

`esp-idf/` is the firmware project for the ESP32 family (see [esp-idf/README.md](esp-idf/README.md)). `web-flasher/` is a front-end-only flashing page:
the user opens it in Chrome or Edge, connects the board with a USB cable, and the page uses Web Serial ([ESP Web Tools](https://esphome.github.io/esp-web-tools/))
to identify the chip and flash the matching firmware. The version number of a published firmware is that commit's UTC date plus the short commit id, for example `20261214-abcdef0`
(`esp-idf/tools/build-firmware.sh`; override it with `OIH_FW_VERSION`). The same string is written into the firmware and into the site's `firmware/index.json`.
A device that is already on the network, when it opens the management page, checks this version against [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/). If it is not the latest release, an update is offered. After confirmation the device downloads this chip's application image and writes it. Do not power off before the update finishes. The management page's `/ota` can still be used to upload by hand.
The flasher page has thirty-five languages: Simplified Chinese, Traditional Chinese, English, Japanese, Korean, Spanish, Portuguese, French, German, Italian, Dutch, Polish, Czech, Slovak, Hungarian, Romanian, Croatian, Swedish, Danish, Bokmål, Finnish, Icelandic, Estonian, Greek, Russian, Ukrainian, Bulgarian, Arabic, Hindi, Bengali, Indonesian, Malay, Vietnamese, Thai, and Turkish. The default follows the browser language (Traditional Chinese for zh-TW and zh-HK, Simplified Chinese for zh-CN, and a region variant such as is-IS uses the corresponding language; Norwegian `no` and `nn` use Bokmål). When nothing matches, English is used. It can be changed from the upper right, and the choice is stored on this machine. Arabic is laid out right to left.

```bash
esp-idf/tools/build-firmware.sh esp32c3 dist/firmware        # one chip's firmware → dist/firmware/esp32c3/
python3 web-flasher/build_site.py --firmware dist/firmware --out dist/site
python3 -m http.server -d dist/site 8000                     # http://localhost:8000/ (Web Serial works on localhost)
```

This directory is synced one way to the public repository [OpenIoTHub/gateway-c](https://github.com/OpenIoTHub/gateway-c), where it sits at the repository root.
`.github/workflows/firmware.yml` runs only in the public repository. This is the full flow that publishes firmware for the ESP32 family: every push to `main` builds one firmware each for esp32, esp32s2, esp32s3, esp32c3, esp32c6, esp32c61, esp32c5, and esp32p4 with ESP-IDF v5.5.3, and esp32s31 with v6.1.1, assembles the flasher site, and deploys it to Cloudflare Pages at [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/). The ESP32-P4 build has no radio of its own: Wi-Fi is provided by an ESP32-C6 coprocessor through ESP-Hosted, as on the ESP32-P4-Function-EV-Board. The ESP32-E22 is a Wi-Fi 6E coprocessor and has no ESP-IDF target, so it is not in this list. A pull request only builds and does not deploy. Deployment needs these filled in under the public repository's Settings → Secrets and variables → Actions:

| Name | Type | Description |
| --- | --- | --- |
| `CLOUDFLARE_API_TOKEN` | Secret | a Cloudflare API token, with permission Account → Cloudflare Pages → Edit |
| `CLOUDFLARE_ACCOUNT_ID` | Secret | the Cloudflare account ID |
| `CLOUDFLARE_PAGES_PROJECT` | Variable (optional) | the Pages project name. The default is `flash-gateway`, and the site is [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/). If the project does not exist, it is created automatically |

If the two Secrets are not both filled in, deployment is skipped. The firmware and the site are still kept as the workflow's artifacts.
Submit changes to `gateway/gateway-c` in the OIH repository: `scripts/sync-gateway-c.sh` splits this directory's history out and fast-forward pushes it to the public repository.
OIH's `sync-gateway-c` workflow runs automatically when `main` has related changes. A change committed directly to the public repository makes the sync fail, and it has to be moved back into OIH first.

## Build options

| Option | Default | Description |
| --- | --- | --- |
| `OIH_WITH_TLS` | `AUTO` | `ConnectSTCP`, `ConnectWss`, `CheckStatus(tls)`, and the backend for the automatic credential request. `AUTO` enables it when OpenSSL is found for a native build. A cross build does not search for OpenSSL; it is enabled only with `-DOIH_WITH_TLS=ON` and an OpenSSL for the target. `OFF` forces it off |
| `OIH_WITH_SSH` | `AUTO` | `ConnectSSH` (libssh2). The search works the same way as `OIH_WITH_TLS`: found on this machine, it is enabled; `AUTO` does not search during a cross build |
| `OIH_WITH_GRPC` | `ON` | HTTP/2 (h2c) and unary gRPC: the local `GatewayLoginManager`, and the client for the automatic credential request (the latter also needs TLS) |
| `OIH_WITH_MDNS_RESPONDER` | `ON` | advertise `_openiothub-gateway._tcp` on the LAN |
| `OIH_WITH_DESKTOP` | `ON` | extended capability `desktop`: report, in `GetGatewayInfo`, the remote-desktop ports this machine is listening on |
| `OIH_ACCESS_LOG_CAPACITY` | empty (that is, 200) | how many access-log entries to keep at most. See "Access log". `0` means it is not compiled in |
| `OIH_STATIC` | `OFF` | statically link the executable |
| `OIH_BUILD_TESTS` | `ON` | build the unit tests (`ctest`) |

When one of them is turned off, the corresponding source file compiles to nothing (or is left out of the build), and the core's other files do not reference the platform interfaces it depends on.
When CMake turns one of them on it defines these macros: `OIH_ENABLE_GRPC`, `OIH_ENABLE_MDNS_RESPONDER`, `OIH_ENABLE_SSH`, `OIH_ENABLE_DESKTOP`,
and `OIH_ENABLE_TUNTAP` (the last one is not controlled by an option; it is defined only on Linux / Android).
`tap` / `tun` currently have no CMake option to turn them off. Platforms that are not Linux and not Android do not compile that code,
and these two capabilities are not offered (the request replies `Unknown service type`). To turn them off at run time, see the next section.

## Gateway information and the capability list

The access client uses `NewService{GetGatewayInfo}` to ask "what this gateway is, and what it can do" ([PROTOCOL §6.1](../../docs/PROTOCOL.md)).
In the reply, `name` is `gateway-c`, `version` / `os` / `arch` are the same as what was reported at login,
and `capabilities` lists only capabilities that this build compiled in, that the platform can actually do, and that the config has not turned off:

| Capability id | When it is offered |
| --- | --- |
| `udp` `serial` `mdns` `portscan` `sysstatus` `multicast` `p2p` `ws` | always (the ESP-IDF firmware follows Kconfig). `serial` carries the parameter `list: true`: `serialList` is supported (see below) |
| `stcp` | there is a TLS backend (`OIH_WITH_TLS`) |
| `ssh` | libssh2 is present (`OIH_WITH_SSH`) |
| `ipv6` | the system has an IPv6 stack |
| `tap` `tun` | Linux / Android only |
| `desktop` | POSIX and Windows (`OIH_WITH_DESKTOP`). Each reply probes 3389 (RDP) and 5900 (VNC) on `127.0.0.1`, with a connect timeout of 300 ms. If neither is open, `endpoints` is an empty array |
| `matter` | discover Matter devices on the LAN (PROTOCOL §6.5). It browses `_matterc._udp` and `_matter._tcp`, and the instance name and TXT stay as the original text. Not offered when the firmware has the mDNS browser trimmed out |
| `files` | **Not offered.** gateway-c is aimed at routers and microcontrollers, and the shared directory was trimmed out. `NewService{files}` replies `Unknown service type` |
| `datagram` | send and receive UDP by datagram (PROTOCOL §6.4). One socket per address family. An IPv6 link-local address is sent out the interface it has been received on; otherwise one copy is sent on every interface that has a link-local address. It declares `bind`: if `Config` gives `{"port":N}`, both sockets are bound to that port (IPv6 sets `IPV6_V6ONLY`; failing to bind only means there is no IPv6; `SO_REUSEADDR` is not set, and if the port is taken the reply is `Code:1`, with the reason in `Msg`). If `port` is present but is not an integer in 1–65535 (including `null`; `4002.0` is taken as 4002), the reply is also `Code:1`. An empty string, a value that is not a JSON object, or a missing `port` uses a system-assigned port. The successful reply's `Result` always carries the IPv4 socket's actual port |
| `ble` | Bluetooth scanning and GATT (PROTOCOL §6.6), with parameters `connections`, `active`, and `raw` (NimBLE supplies the raw advertisement bytes, so it is `true`). It is listed only when the platform layer implements the Bluetooth interface and the controller opens successfully. Right now that is only the ESP-IDF firmware (NimBLE, Kconfig `OIH_BLE`; see [esp-idf/README.md](esp-idf/README.md)). The desktop build (POSIX, Windows) does not offer it |

On this machine (darwin arm64, OpenSSL + libssh2) the default list is
`stcp udp ws ssh serial mdns portscan sysstatus ipv6 multicast p2p desktop datagram matter`, and the startup log has a line `提供的能力`.

`NewService{serialList}` ([PROTOCOL §6.7](../../docs/PROTOCOL.md)) lists the serial ports on the gateway host and their USB identifiers. The access client uses that to recognize
a Zigbee / Z-Wave coordinator, then opens it with `ConnectSerialPort`. It only lists them; it does not open them, and it does not change the port's state. When `serial` is turned off, this is also handled as "not recognized".

| Platform | Ports listed | USB identifiers |
| --- | --- | --- |
| Linux (including Android) | `ttyS`, `ttyUSB`, `ttyXRUSB`, `ttyACM`, `ttyAMA`, `rfcomm`, `ttyAP`, and `ttyGS` under `/sys/class/tty` that have a `device`. The name is `/dev/…`. Like pyserial, it does not list ports on the `platform` bus (mostly `ttyS` devices the 8250 driver reserved that do not really exist) | for `ttyUSB`, two levels up, and for `ttyACM`, one level up, is the USB device. Read its `idVendor`, `idProduct`, `product`, `manufacturer`, and `serial` |
| macOS | `/dev/cu.*` | left empty |
| other BSDs | `cuaU`, `cuau`, `cua0`, `dtyU`, and `dty0` under `/dev` (control devices whose names contain a dot do not count) | left empty |
| Windows | devices in SetupAPI's Ports and Modem classes whose `PortName` is `COM…` | `VID_`, `PID_`, and the serial number from the instance ID. The product name is the device description reported by the bus, and the manufacturer is the driver's `Mfg` |
| ESP32 | UARTs enabled in Kconfig (not including the log console), with names like `uart1` | left empty |

A few more can be turned off in the config file ([PROTOCOL §13](../../docs/PROTOCOL.md)):

```yaml
capabilities:
    disabled: [ssh, tap, tun]   # capability ids that are not offered
    files:                      # gateway-c does not use this; it only keeps it unchanged
        root: /srv/share
        readonly: false
```

- A capability that was turned off does not appear in the list. A request for it is handled as "not recognized": connection-style requests (`ConnectUDP` and the like) close the stream immediately,
  and `NewService` replies `JsonResponse{Code:1, Msg:"Failed", Result:"Unknown service type"}`. A capability that was not compiled in is handled the same way.
- `disabled` can be written as an inline sequence `[a, b]` or a block sequence (`- a`). A form that cannot be read (for example an inline sequence broken across lines) is reported as an error and the file is refused.
  It will not quietly leave on a capability the user turned off. Unknown ids are ignored.
- When gateway-c rewrites the config file (saving a token, filling in the uuid), the whole `capabilities` section, comments included, is written back unchanged and placed at the end of the file.
  If the file did not already have this key, it is not added. `-t <token>` mode does not read the config file and does not trim.
- `startTime` / `uptime` count from when the gateway object is created, which happens right after the process starts.

Memory limits are in `include/oih/oih_config.h` (`OIH_GRPC_MAX_MESSAGE`, `OIH_H2_*`, and others), and any of them can be overridden with `-D`.
The HPACK static table and the Huffman tree are in `src/core/oih_hpack_tables.h`, generated by `tools/gen_hpack_tables.py` from
`golang.org/x/net/http2/hpack`. A normal build does not need to run that script again.

## Access log

The gateway records what the access client most recently asked it to do ([PROTOCOL §12.1](../../docs/PROTOCOL.md)). Each entry is a type (`tcp` `stcp` `udp` `ssh` `ws` `wss`
`serial` `service` `check`), a target, whether it succeeded, the failure reason, how many times it happened in a row, and the time of the most recent one.
The built-in page `/` lists the most recent 50 under the QR code and refreshes every 5 seconds. `GET /api/access-log[?limit=N]` returns JSON, newest first.

- **In memory only, and the count is fixed.** The log is a fixed-length array inside the gateway object (200 entries by default, 408 bytes each, about 80 KiB in all).
  When it is full, the oldest is overwritten. Recording does not allocate, does not write a file, and is cleared on restart.
  When `target` is over 256 bytes, or `error` is over 128 bytes, it is truncated on a UTF-8 character boundary.
- A request whose type, target, and result all match the newest entry does not add a record. It only increments the count and updates the time and the reason.
- Forwarding requests are recorded as soon as the dial result is known (without waiting for forwarding to finish). `NewService` is judged by whether the gateway gave a successful reply.
  A request for a capability that was trimmed or turned off is recorded as a failure, with reason `disabled`. `Ping`, work connections, subsessions, and P2P negotiation are not recorded.
- Credentials are not recorded: `ConnectSSH` records only `host:port`. userinfo, the query string, and the fragment are removed from a URL. When the URL contains `@`, the raw dial error is not recorded either
  (this implementation's WebSocket client does not accept userinfo, and the error would contain it). This implementation has no `files`, so a subservice records only the type.
- The page's script fills the table using only `textContent`. Strings in the JSON are escaped by the usual rules (and `<` `>` `&` are written as `\u00XX`; an invalid UTF-8 byte is replaced with U+FFFD).

The capacity is fixed at compile time: `-DOIH_ACCESS_LOG_CAPACITY=<count>`. `0` means it is not compiled in (the API is still there, and returns `{"capacity":0,"entries":[]}`).
The per-entry string limits are `OIH_ACCESS_LOG_TARGET_MAX` / `OIH_ACCESS_LOG_ERROR_MAX` (`include/oih/oih_config.h`).
The ESP-IDF firmware gets them from Kconfig: 32 entries and 128 / 64 bytes by default (about 7 KiB).

When another program embeds the core, use `oih_gateway_access_log()` (take a snapshot),
`oih_gateway_access_log_json()` (the §12.1 response body), `oih_gateway_access_log_capacity()`, and `oih_gateway_access_record()` from `include/oih/oih_gateway.h`.
The ring buffer itself, and the small helpers that tidy up `target`, are in `include/oih/oih_access_log.h`.

## Runtime status API

`GET /api/status` returns the gateway's current status, for a management UI (other implementations do not have this API):

```json
{"name":"gateway-c","version":"0.1.0","os":"linux","arch":"arm64","uptime":123,
 "logged":true,"online":true,"runId":"<RunId>","serverHost":"<server>",
 "qrUrl":"https://iothub.cloud/a/g?id=<RunId>","capabilities":["stcp","udp"]}
```

- `logged`: whether login credentials already exist (a server session has been added). `online`: whether the main connection to the server is online right now.
  Without credentials, `runId` / `serverHost` / `qrUrl` are empty strings. `uptime` counts from when the built-in HTTP service started, in seconds.
- With `?qr=1` and credentials already present, there is an extra `qrSvg` field, the QR code's SVG text (the same as `/DisplayQrHandler`).
- The contents do not go beyond what `/DisplayQrHandler` and the startup log already give, and they do not include the token.

## Feature comparison (relative to gateway-go)

| Feature | Status | Notes |
| --- | --- | --- |
| Login, reconnect after a disconnect, multiple servers | ✅ | |
| Work connections (`RequestNewWorkConn` / `GatewayWorkConn`) | ✅ | |
| `ConnectTCP` / `ConnectUDP` | ✅ | A failed dial closes the stream |
| `ConnectSTCP` | ✅ | Needs an OpenSSL backend. The trust store includes `SSL_CERT_FILE` |
| `ConnectWs` / `ConnectWss` | ✅ | `wss` needs an OpenSSL backend |
| `ConnectSSH` | ✅ | `OIH_WITH_SSH`. Password authentication, the host key is not checked, an `xterm` 80×25 pseudo-terminal + a shell |
| `ConnectSerialPort` | ✅ | Round-trip tested with a pseudo-terminal on POSIX. On Windows it is CreateFile + DCB + overlapped I/O. The MinGW cross-compile passed. **Not run and verified on Windows.** The RS485-related options are not implemented |
| `NewService{serialList}` | ✅ | See "Gateway information and the capability list". Compiled successfully on 2026-12-08 (this machine, MinGW, the Android NDK, and ESP-IDF). **Not verified by running** |
| `NewSubSession`, `Ping`, `CheckStatusRequest` | ✅ | |
| P2P (`ReqNewP2PCtrlAsServer` / `AsClient`) | ✅ | KCP + FEC(10,3). Reed-Solomon encoding and recovery are both implemented here |
| `mDNSFind` | ✅ | Real network browsing, merged with services registered on this machine |
| `scanPort` | ✅ | |
| `GetSystemStatus` | ✅ | |
| `ListenMulticastUDP` | ✅ | |
| `GetIPv6Addr` | ✅ | The dial-back direction is always available. The listening port is the next row |
| IPv6 direct-connect listening | ✅ | **Off by default.** `--ipv6-listen` or `GatewayEnableIPv6Listen=1` |
| `tap` / `tun` | ⚠️ | Linux / Android only (`/dev/net/tun`). The musl and Android NDK cross-compiles passed. **Not verified by running** (creating an interface needs root) |
| `GetGatewayInfo` (gateway information and the capability list) | ✅ | See "Gateway information and the capability list" |
| Extended capability `desktop` | ✅ | It only reports RDP / VNC ports that are already listening on this machine. The data still goes through `ConnectTCP`. The ESP-IDF firmware does not offer it |
| Extended capability `files` | ❌ | Intentionally not implemented |
| Extended capabilities `datagram` / `matter` | ✅ | The access client uses this to decide whether a Matter device can be added on this gateway. Commissioning and control stay on the access client |
| Extended capability `ble` | ⚠️ | Only in the ESP-IDF firmware (NimBLE). The core is in `src/core/oih_ble.c`. The platform interface is the "Bluetooth Low Energy" section of `oih_pal.h` (the comment heading `蓝牙低功耗`). Compiled successfully on 2026-12-08. The unit test `test_ble` (a fake platform layer) is written and **has not been run**. It has not been put on real hardware |
| `DeleteGatewayJwt` | ✅ | Deletes the local credentials, replies `OK`, and disconnects that server (the Go version is an empty implementation) |
| Terminal QR code, built-in HTTP page (default 34323) | ✅ | `/` is the page, and `/DisplayQrHandler` returns SVG. The page follows the browser language (English, Simplified Chinese, Traditional Chinese, Japanese, Korean). If none matches, it shows English |
| Runtime status `/api/status[?qr=1]` | ✅ | Specific to gateway-c, for a management UI (LuCI). See "Runtime status API" |
| Access log (`/api/access-log` and the table on the page) | ✅ | A fixed-length ring buffer in memory. See "Access log" |
| Local gRPC `GatewayLoginManager` (55443) | ✅ | h2c, unary calls; no gRPC reflection. The port is `--grpc-port` |
| mDNS advertisement `_openiothub-gateway._tcp` | ✅ | The instance name is `OpenIoTHubGateway-<uuid>`, and the port is the local gRPC port. If gRPC did not start listening, there is no advertisement. A goodbye is sent on exit |
| Automatic credential request from the cloud on first run | ✅ | When the config has no token, it calls `GenerateJwtQRCodePair` over gRPC on TLS. TLS and gRPC are required. `OIH_IOT_MANAGER_ADDR=off` turns it off. If the request does not succeed (for example the Internet is not up yet at boot) it retries, doubling the interval from 10 seconds, up to about 5 minutes |

## Differences from gateway-go

- **A failed dial closes the stream.** When a dial such as `ConnectTCP` fails, the Go version does not close the stream, so the access client can only wait for its own timeout.
  `ConnectSSH` (handshake, authentication, or requesting a terminal failed) and `tap` / `tun` (create failed) also close the stream immediately.
- **`scanPort` returns a result normally.** The Go version's implementation deadlocks when the scan finishes.
- **`DeleteGatewayJwt` really deletes the credentials and disconnects.** The Go version does nothing when it receives one.
- **The IPv6 direct-connect listener is off by default.** This entry has no authentication in the protocol (marked TODO in the Go source):
  any host that can connect to this port can use the gateway to reach the LAN. When it is needed, turn it on explicitly with `--ipv6-listen`.
- **`GetIPv6Addr` does not visit a public echo site.** When `OIH_PUBLIC_IPV6` is set, the address in the reply is that value.
  When it is not set, a UDP6 socket is `connect`ed to `2001:4860:4860::8888` (no datagram is sent), and the source address the system chose is used.
  Only global unicast addresses in `2000::/3` are accepted. When listening is not on, the address in the reply is empty and the port is 0.
- **Handshake, authentication, requesting a terminal, and starting the shell for `ConnectSSH` share a 20-second limit** (the Go version has no limit).
  The stream is closed after the remote shell ends or authentication fails. The host key is not checked, matching the Go version's `InsecureIgnoreHostKey`.
- **`tap` / `tun` create a TAP only on Linux / Android** (`IFF_TAP | IFF_NO_PI`; there is no framing between the stream and the interface).
  The interface name is `OpenIoTHub-` plus the last 4 digits of the unix time (if the name is taken, the next one is tried). The address is `192.168.69.1/24`, configured with ioctl, and the `ip` command is not called.
  Other platforms (including macOS and Windows) do not offer these two capabilities, and the request replies `Unknown service type` (previously it closed the stream directly).
- **mDNS advertisement is IPv4 only.** AAAA records are still written inside the IPv4 packets. Names are not probed (the instance name and the hostname use the gateway UUID to stay unique).
  It answers only queries whose source address falls in the subnet of one of this machine's interfaces.
- **Local gRPC is a hand-written HTTP/2 + HPACK.** Unary calls only, and no reflection. A single message is at most 64 KiB by default.
- **The automatic credential request honors `HTTPS_PROXY`.** If the proxy is unreachable, or the scheme is not `http`, it fails immediately and does not switch to a direct connection.
  When a token already exists (the config file, `-t`, or injected through local gRPC), the manager backend is not contacted again.
- When cross-compiling with `OIH_WITH_TLS=AUTO` and `OIH_WITH_SSH=AUTO`, TLS and SSH are not included,
  and `ConnectSTCP` / `ConnectWss` / `ConnectSSH` / the automatic credential request are unavailable.

## Target platforms

Platform-specific code is concentrated in `src/platform/posix`, `src/platform/win32`, and the optional `src/platform/ssh`.
The cross builds below are configured with `AUTO`, so they do not include TLS or SSH. They compiled on this machine (darwin arm64) on 2026-12-02,
with 0 compiler warnings. They were not run on the corresponding target systems.

| Target | How it was built | Result |
| --- | --- | --- |
| This machine (darwin arm64) | default configuration, OpenSSL + libssh2 | passed (including ctest and interop; see below) |
| Windows x86_64, i686 | MinGW (`x86_64-w64-mingw32-gcc`, `i686-w64-mingw32-gcc`) | compiled (including the Windows serial port) |
| Linux x86_64, aarch64 (musl, statically linked) | `cmake/toolchain-musl-clang.cmake`, clang + lld | compiled (including `tap` / `tun`) |
| Android arm64-v8a, armeabi-v7a (android-24) | the Android NDK toolchain | compiled (including `tap` / `tun`) |

```bash
# Windows x86_64
cmake -S gateway/gateway-c -B build/gateway-c-mingw64 -DCMAKE_SYSTEM_NAME=Windows \
      -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
cmake --build build/gateway-c-mingw64 -j

# Statically linked musl Linux (when the musl toolchain's gcc cannot run on this machine, use clang + lld instead)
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

A Release build on macOS arm64 is about 297 KB after symbols are stripped (about 228 KB before these capabilities were added).
With the same configuration, turning off TLS, SSH, gRPC, and the mDNS advertisement leaves about 227 KB. libssh2 and OpenSSL are linked dynamically and are not counted in those sizes.

ESP32: the split between the core and the platform abstraction layer was made for this target. Every one of the capabilities above can be left uncompiled
(do not define the matching `OIH_ENABLE_*`, and leave `oih_ipv6.c` out of the project entirely).
The `esp-idf/` firmware and the `src/platform/esp-idf/` platform layer are maintained separately.
`reference/espgateway` is an independent port that has already been verified on real hardware. Its platform layer is a useful reference for how to write one.

The extended capability `ble` requires the platform layer to implement the "Bluetooth Low Energy" section of `oih_pal.h` and to define `OIH_ENABLE_BLE=1` at build time
(the ESP-IDF firmware's implementation is `src/platform/esp-idf/ble_nimble.c`). The platform layer only provides blocking primitives for scanning, connecting, the three discovery operations, and read and write.
Frames, connection numbers, the service tree, finding a CCCD to subscribe, merging and deduplicating advertisements, and several streams sharing one controller all live in the core. Switching to another Bluetooth stack does not require rewriting those.

If the firmware is to turn on mDNS advertisement, the platform layer has to implement the "network interfaces" section of `oih_pal.h`
(the comment heading `网络接口`; `oih_pal_netif_addrs`, `oih_pal_mac_address`, `oih_sock_udp_join_group_on`, `oih_sock_udp_set_multicast_if`).
`tap` / `tun` (`oih_tuntap_*`) are called only when `OIH_ENABLE_TUNTAP` is defined.

## Tests

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Debug
cmake --build build/gateway-c -j
ctest --test-dir build/gateway-c --output-on-failure

tests/interop/run.sh -server go -gateway c     # end-to-end interop tests against the Go server
tests/interop/run.sh -server rs -gateway c     # against the Rust server
```

2026-12-02, this machine (darwin arm64):

- All 14 `ctest` items passed (0 failed, 0 skipped), including HPACK, HTTP/2, local gRPC, the mDNS responder, and loopback interop with grpc-go (`go_interop`, including a local fake backend for the automatic credential request).
- The same 14 passed under AddressSanitizer + UBSan and under ThreadSanitizer. `go_interop` under ASan once failed because the test script treated the previous round's log as "already listening". After that was fixed, a rerun passed.
- Interop (`-include-unimplemented`; the harness sets `GatewayEnableIPv6Listen=1`, `OIH_PUBLIC_IPV6=::1`, and `SSL_CERT_FILE`):
  against server-go, **32 passed, 0 failed, 3 skipped** (`stcp.public` had no public-network target specified,
  and `server.tls_login` and `server.https_proxy` are existing limits of server-go);
  against server-rs, **34 passed, 0 failed, 1 skipped** (`stcp.public` only).
  `gateway.local_grpc`, `gateway.mdns_advertise`, `ipv6.gateway_listens`, `ipv6.gateway_dials`,
  `ssh.shell`, `ssh.shell_exit`, `ssh.bad_password`, and `stcp.local` all passed.
- This run did not set `OIH_STCP_TARGET`, and it did not access the Internet.

2026-12-03, after adding `GetGatewayInfo`, capability trimming, and `desktop`, on this machine (darwin arm64):

- Of the 14 `ctest` items, 13 passed and 0 failed. `go_interop` was skipped: `libs/openiothub_grpc_api` in the workspace is being changed,
  and `tests/gotools`'s `go.mod` needs `go mod tidy` before it can build. Unrelated to this change.
  `test_config` and `test_gateway` passed under AddressSanitizer + UBSan.
- Interop (`-include-unimplemented`): against server-go, **38 passed, 0 failed, 8 skipped**; against server-rs, **40 passed, 0 failed, 6 skipped**.
  `service.gateway_info` and `desktop.endpoints` passed. The 5 `files.*` cases were skipped because `files` is not in the list, which is expected.
- The MinGW (x86_64) cross-compile passed, with 0 warnings, and it was not run on Windows. The ESP-IDF firmware changes were not compile-verified.

2026-12-03, after adding the access log, on this machine (darwin arm64):

- Of the 15 `ctest` items, 14 passed and 0 failed (the new `test_access_log`). `go_interop` is still skipped because `tests/gotools` needs `go mod tidy`.
  The same 14 passed under AddressSanitizer + UBSan. Under ThreadSanitizer, `test_gateway` and `test_access_log` were run, and they passed.
  Builds with `-DOIH_ACCESS_LOG_CAPACITY=0`, and with 32 entries and 128 / 64 bytes, also ran those two. Compiler warnings were 0.
- Under ESP-IDF v5.5.3 the esp32c3 default configuration builds (the firmware gained `/api/access-log`; the management page did not gain a table). It was not put on a board or run in QEMU.
- Interop (against server-go, the default case set): **39 passed, 0 failed, 8 skipped**. The new `gateway.access_log` passed.
  The skips are `stcp.public`, server-go's two TLS limits, and the 5 `files.*`. server-rs was not run.
- It was not recompiled with MinGW, and it was not run on Windows.

2026-12-03, after adding the OpenWrt packaging (`openwrt/`), `/api/status`, `--http-port` / `--http-addr` / `--disable` / `--quiet`,
and retries of the credential request, on this machine (darwin arm64):

- Of the 15 `ctest` items, 14 passed and 0 failed (`go_interop` is still skipped). Interop against server-rs: **41 passed, 0 failed, 6 skipped**.
- The musl cross-compile (aarch64 and x86_64, statically linked, without TLS / SSH) passed, with 0 warnings.
- The two OpenWrt packages were not built in the SDK and were not run on a device. How the LuCI page was verified is in [openwrt/README.md](openwrt/README.md).
