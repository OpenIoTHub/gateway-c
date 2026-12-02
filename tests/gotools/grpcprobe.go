package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"strings"
	"sync"
	"time"

	pb "github.com/OpenIoTHub/openiothub_grpc_api/pb-go/proto/gateway"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials/insecure"
	"google.golang.org/grpc/encoding/gzip"
	"google.golang.org/grpc/metadata"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/types/known/emptypb"
)

// grpcProbe 用真实的 grpc-go 客户端检验网关的本地 gRPC（pb.GatewayLoginManager）：
// 正常调用、并发与连接复用、未知方法、畸形 token、压缩请求、大 metadata、超大消息。
//
//	-expect-logged   网关当前是否已登录（决定 LoginStatus 与 LoginServerByToken 的期望）
//	-token           未登录时用它注入并期望登录成功（随后 LoginStatus 变为 true）
func grpcProbe(args []string) error {
	fs := flag.NewFlagSet("grpc-probe", flag.ExitOnError)
	addr := fs.String("addr", "127.0.0.1:55443", "gateway gRPC address")
	expectLogged := fs.Bool("expect-logged", true, "whether the gateway is expected to be logged in")
	token := fs.String("token", "", "gateway token to inject when not logged in")
	fs.Parse(args)

	conn, err := grpc.NewClient(*addr, grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		return err
	}
	defer conn.Close()
	client := pb.NewGatewayLoginManagerClient(conn)
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()

	step := func(name string, fn func() error) error {
		start := time.Now()
		if err := fn(); err != nil {
			return fmt.Errorf("%s: %w", name, err)
		}
		fmt.Printf("ok   %s (%v)\n", name, time.Since(start).Round(time.Millisecond))
		return nil
	}

	checkStatus := func(want bool) error {
		resp, err := client.CheckGatewayLoginStatus(ctx, &emptypb.Empty{})
		if err != nil {
			return err
		}
		if resp.Code != 0 || resp.Message != "网关登录状态" || resp.LoginStatus != want {
			return fmt.Errorf("unexpected response %+v (want LoginStatus=%v)", resp, want)
		}
		return nil
	}

	steps := []struct {
		name string
		fn   func() error
	}{
		{"check_status", func() error { return checkStatus(*expectLogged) }},
		// 同一条连接上的大量串行调用：动态表、流 ID 增长、窗口归还
		{"sequential_500", func() error {
			for i := 0; i < 500; i++ {
				if err := checkStatus(*expectLogged); err != nil {
					return fmt.Errorf("call %d: %w", i, err)
				}
			}
			return nil
		}},
		// 并发调用：超过服务端并发流上限的部分由 grpc-go 排队
		{"concurrent_64", func() error {
			var wg sync.WaitGroup
			errs := make(chan error, 64)
			for i := 0; i < 64; i++ {
				wg.Add(1)
				go func() {
					defer wg.Done()
					for k := 0; k < 20; k++ {
						if err := checkStatus(*expectLogged); err != nil {
							errs <- err
							return
						}
					}
				}()
			}
			wg.Wait()
			close(errs)
			return <-errs
		}},
		// 多条连接
		{"connections_8", func() error {
			for i := 0; i < 8; i++ {
				c, err := grpc.NewClient(*addr, grpc.WithTransportCredentials(insecure.NewCredentials()))
				if err != nil {
					return err
				}
				_, err = pb.NewGatewayLoginManagerClient(c).CheckGatewayLoginStatus(ctx, &emptypb.Empty{})
				c.Close()
				if err != nil {
					return fmt.Errorf("connection %d: %w", i, err)
				}
			}
			return nil
		}},
		{"unknown_method", func() error {
			err := conn.Invoke(ctx, "/pb.GatewayLoginManager/NoSuchMethod", &emptypb.Empty{}, &pb.LoginResponse{})
			if status.Code(err) != codes.Unimplemented {
				return fmt.Errorf("want Unimplemented, got %v", err)
			}
			return nil
		}},
		// 大 metadata：Huffman 与动态表（服务端声明的头部列表上限是 8 KiB，更大的会被 grpc-go 在本地拒绝）
		{"metadata_4k", func() error {
			md := metadata.Pairs("x-big", strings.Repeat("abcdefgh", 500), "x-bin-bin", string([]byte{0, 1, 2, 250, 251, 252}))
			mctx := metadata.NewOutgoingContext(ctx, md)
			for i := 0; i < 5; i++ {
				if _, err := client.CheckGatewayLoginStatus(mctx, &emptypb.Empty{}); err != nil {
					return err
				}
			}
			return nil
		}},
		// 压缩的请求：服务端不支持，应明确回 Unimplemented 而不是挂起或断开
		{"gzip_request", func() error {
			_, err := client.LoginServerByToken(ctx, &pb.Token{Value: strings.Repeat("x", 200)}, grpc.UseCompressor(gzip.Name))
			if status.Code(err) != codes.Unimplemented {
				return fmt.Errorf("want Unimplemented, got %v", err)
			}
			return checkStatus(*expectLogged) // 连接仍然可用
		}},
		// 超过服务端消息上限（64 KiB）的请求：ResourceExhausted，连接仍然可用
		{"oversized_request", func() error {
			_, err := client.LoginServerByToken(ctx, &pb.Token{Value: strings.Repeat("y", 200_000)})
			if status.Code(err) != codes.ResourceExhausted {
				return fmt.Errorf("want ResourceExhausted, got %v", err)
			}
			return checkStatus(*expectLogged)
		}},
	}
	if *expectLogged {
		steps = append(steps, struct {
			name string
			fn   func() error
		}{"login_when_logged", func() error {
			resp, err := client.LoginServerByToken(ctx, &pb.Token{Value: "whatever"})
			if err != nil {
				return err
			}
			if resp.Code != 1 || !resp.LoginStatus || resp.Message != "网关已经登录服务器" {
				return fmt.Errorf("unexpected response %+v", resp)
			}
			return nil
		}})
	} else {
		steps = append(steps, struct {
			name string
			fn   func() error
		}{"login_bad_token", func() error {
			// 与 gateway-go 一致：token 无法解析时返回 gRPC 错误
			_, err := client.LoginServerByToken(ctx, &pb.Token{Value: "not-a-jwt"})
			if status.Code(err) != codes.Unknown {
				return fmt.Errorf("want Unknown, got %v", err)
			}
			return checkStatus(false)
		}})
		if *token != "" {
			steps = append(steps, struct {
				name string
				fn   func() error
			}{"login_by_token", func() error {
				resp, err := client.LoginServerByToken(ctx, &pb.Token{Value: "  " + *token + "\n"})
				if err != nil {
					return err
				}
				if resp.Code != 0 || !resp.LoginStatus || resp.Message != "登录成功！" {
					return fmt.Errorf("unexpected response %+v", resp)
				}
				if err := checkStatus(true); err != nil {
					return err
				}
				// 再次注入：已登录，拒绝
				resp, err = client.LoginServerByToken(ctx, &pb.Token{Value: *token})
				if err != nil {
					return err
				}
				if resp.Code != 1 || !resp.LoginStatus {
					return fmt.Errorf("second login: unexpected response %+v", resp)
				}
				return nil
			}})
		}
	}
	for _, s := range steps {
		if err := step(s.name, s.fn); err != nil {
			return err
		}
	}
	if ctx.Err() != nil {
		return errors.New("timed out")
	}
	return nil
}
