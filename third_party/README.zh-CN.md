# third_party

[English](README.md)

本目录下的代码原样引入（vendored），各自保留原始许可声明。

| 目录 | 来源 | 版本 | 许可 | 用途 |
| --- | --- | --- | --- | --- |
| `cjson/` | https://github.com/DaveGamble/cJSON | v1.7.19 | MIT（`cjson/LICENSE`） | 控制消息与子服务的 JSON 编解码 |
| `qrcodegen/` | https://github.com/nayuki/QR-Code-generator （C 版） | 随 reference/espgateway 引入的快照 | MIT（见源文件头部） | 终端与 HTTP 页面的二维码 |
| `ikcp/` | https://github.com/skywind3000/kcp | master@b1a7a21 | MIT（`ikcp/LICENSE`） | P2P 的 KCP ARQ |

## 本地改动

- `cjson/cJSON.c`：`cJSON_ParseWithLengthOpts` 中对全局错误指针 `global_error` 的两处写入用
  `#ifndef CJSON_NO_GLOBAL_ERROR` 包了起来。该全局变量不是线程安全的（多个线程同时解析会产生数据竞争），
  gateway-c 的构建定义了 `CJSON_NO_GLOBAL_ERROR`，因此 `cJSON_GetErrorPtr()` 恒返回空指针位置，本工程不使用它。
  未定义该宏时行为与上游完全一致。
- 其余文件未改动。构建时另通过编译定义把 `CJSON_NESTING_LIMIT` 收紧为 64。
