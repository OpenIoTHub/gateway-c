// oih-gwc-tools：gateway-c 测试用的 Go 小工具（用真实的 Go 协议栈充当对端 / 生成测试向量）。
//
//	oih-gwc-tools hpack-vectors > ../vectors/hpack_vectors.h    用 x/net 的 HPACK 编码器生成向量
//	oih-gwc-tools grpc-probe -addr 127.0.0.1:55443 [...]        用 grpc-go 客户端探测本地 gRPC
//	oih-gwc-tools mock-manager -dir <目录> [...]                 TLS 上的假管理后端（PublicApi）
//	oih-gwc-tools connect-proxy -dir <目录> -to <地址>           最小的 HTTP CONNECT 代理
//	oih-gwc-tools token [...] / free-port                       测试用 token / 空闲端口
//
// 向量已随源码提交，不需要每次生成；其余子命令由 tests/run_go_interop.sh 驱动
// （ctest 的 go_interop 用例，找不到 Go 工具链时跳过）。
package main

import (
	"fmt"
	"os"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: oih-gwc-tools <hpack-vectors|grpc-probe|mock-manager|connect-proxy|token|free-port> [flags]")
		os.Exit(2)
	}
	var err error
	switch os.Args[1] {
	case "hpack-vectors":
		err = hpackVectors()
	case "grpc-probe":
		err = grpcProbe(os.Args[2:])
	case "mock-manager":
		err = mockManager(os.Args[2:])
	case "connect-proxy":
		err = connectProxy(os.Args[2:])
	case "token":
		err = tokenCmd(os.Args[2:])
	case "free-port":
		err = freePort()
	default:
		err = fmt.Errorf("unknown command %q", os.Args[1])
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "oih-gwc-tools:", err)
		os.Exit(1)
	}
}
