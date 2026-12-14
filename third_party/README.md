# third_party

[简体中文](README.zh-CN.md)

The code under this directory is vendored as-is. Each tree keeps its original license notice.

| Directory | Source | Version | License | Purpose |
| --- | --- | --- | --- | --- |
| `cjson/` | https://github.com/DaveGamble/cJSON | v1.7.19 | MIT (`cjson/LICENSE`) | JSON encoding and decoding for control messages and subservices |
| `qrcodegen/` | https://github.com/nayuki/QR-Code-generator (C version) | the snapshot brought in with reference/espgateway | MIT (see the header of the source file) | QR codes for the terminal and the HTTP page |
| `ikcp/` | https://github.com/skywind3000/kcp | master@b1a7a21 | MIT (`ikcp/LICENSE`) | KCP ARQ for P2P |

## Local changes

- `cjson/cJSON.c`: the two writes to the global error pointer `global_error` inside `cJSON_ParseWithLengthOpts` are wrapped in `#ifndef CJSON_NO_GLOBAL_ERROR`. That global is not thread-safe (parsing on several threads at once races on it). The gateway-c build defines `CJSON_NO_GLOBAL_ERROR`, so `cJSON_GetErrorPtr()` always returns a null pointer. This project does not use it. When that macro is not defined, the behavior matches upstream exactly.
- The other files are unchanged. The build also tightens `CJSON_NESTING_LIMIT` to 64 through a compile definition.
