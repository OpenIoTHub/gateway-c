module github.com/OpenIoTHub/OIH/gateway/gateway-c/tests/rsvectors

go 1.24.0

// 协议库版本与 libs/utils、tests/interop 保持一致；golang.org/x/* 取较新版本以便用新版 Go 构建。
require (
	github.com/klauspost/reedsolomon v1.9.13
	github.com/xtaci/kcp-go/v5 v5.6.1
)

require (
	github.com/klauspost/cpuid/v2 v2.0.6 // indirect
	github.com/pkg/errors v0.9.1 // indirect
	github.com/templexxx/cpu v0.0.7 // indirect
	github.com/templexxx/xorsimd v0.4.1 // indirect
	github.com/tjfoc/gmsm v1.3.2 // indirect
	golang.org/x/crypto v0.46.0 // indirect
	golang.org/x/net v0.48.0 // indirect
	golang.org/x/sys v0.39.0 // indirect
)
