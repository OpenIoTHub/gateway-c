module github.com/OpenIoTHub/OIH/gateway/gateway-c/tests/gotools

go 1.24.0

// 依赖版本与 tests/interop 保持一致
require (
	github.com/OpenIoTHub/openiothub_grpc_api v1.2.4
	golang.org/x/net v0.48.0
	google.golang.org/grpc v1.77.0
	google.golang.org/protobuf v1.36.10
)

require (
	golang.org/x/sys v0.39.0 // indirect
	golang.org/x/text v0.32.0 // indirect
	google.golang.org/genproto/googleapis/rpc v0.0.0-20251022142026-3a174f9686a8 // indirect
)

// 以工作区内的 proto 生成代码为准
replace github.com/OpenIoTHub/openiothub_grpc_api => ../../../../libs/openiothub_grpc_api
