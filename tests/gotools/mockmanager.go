package main

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"flag"
	"fmt"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"sync/atomic"
	"time"

	pb "github.com/OpenIoTHub/openiothub_grpc_api/pb-go/proto/manager"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/types/known/emptypb"
)

// mockManager 是"管理后端"（线上为 api.iot-manager.iothub.cloud:50051）的本地替身：
// TLS（ALPN h2）上的 grpc-go 服务端，只实现 pb.PublicApi/GenerateJwtQRCodePair。
// 用于验证网关"首次运行自动申请凭据"的整条链路，测试中绝不访问线上服务。
//
// 启动后在 -dir 下写出：
//
//	ca.pem     签发服务端证书的测试 CA（网关经 SSL_CERT_FILE 信任它）
//	addr       监听地址 localhost:<端口>（写出即表示已就绪）
//	calls      每收到一次 GenerateJwtQRCodePair 追加一行
//
// 返回的网关 JWT 指向 -server-host:-server-port（通常是一个没人监听的本机端口）。
func mockManager(args []string) error {
	fs := flag.NewFlagSet("mock-manager", flag.ExitOnError)
	dir := fs.String("dir", ".", "output directory for ca.pem / addr / calls")
	runID := fs.String("run-id", "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", "RunId of the issued token")
	serverHost := fs.String("server-host", "127.0.0.1", "Host claim of the issued token")
	serverPort := fs.Int("server-port", 9, "TcpPort claim of the issued token")
	fail := fs.String("fail", "", "if set, GenerateJwtQRCodePair fails with this message (code Unavailable)")
	fs.Parse(args)

	caPEM, cert, err := issueLocalhostCert()
	if err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(*dir, "ca.pem"), caPEM, 0644); err != nil {
		return err
	}
	lis, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return err
	}
	srv := grpc.NewServer(grpc.Creds(credentials.NewTLS(&tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	})))
	api := &publicAPI{dir: *dir, runID: *runID, host: *serverHost, port: *serverPort, fail: *fail}
	pb.RegisterPublicApiServer(srv, api)

	addr := fmt.Sprintf("localhost:%d", lis.Addr().(*net.TCPAddr).Port)
	if err := os.WriteFile(filepath.Join(*dir, "addr"), []byte(addr), 0644); err != nil {
		return err
	}
	fmt.Println("mock-manager listening on", addr)
	return srv.Serve(lis)
}

type publicAPI struct {
	pb.UnimplementedPublicApiServer
	dir   string
	runID string
	host  string
	port  int
	fail  string
	calls atomic.Int32
}

func (p *publicAPI) GenerateJwtQRCodePair(ctx context.Context, _ *emptypb.Empty) (*pb.JwtQRCodePair, error) {
	n := p.calls.Add(1)
	f, err := os.OpenFile(filepath.Join(p.dir, "calls"), os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0644)
	if err == nil {
		fmt.Fprintf(f, "call %d\n", n)
		f.Close()
	}
	if p.fail != "" {
		return nil, status.Error(codes.Unavailable, p.fail)
	}
	return &pb.JwtQRCodePair{
		GatewayJwt:         fakeGatewayToken(p.runID, p.host, p.port),
		QRCodeForMobileAdd: fmt.Sprintf("https://iothub.cloud/a/g?id=%s&host=%s", p.runID, p.host),
	}, nil
}

// issueLocalhostCert 生成一个测试 CA 并用它签发 localhost / 127.0.0.1 / ::1 的服务端证书。
func issueLocalhostCert() (caPEM []byte, leaf tls.Certificate, err error) {
	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, leaf, err
	}
	caTmpl := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "oih gateway-c test CA"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature,
	}
	caDER, err := x509.CreateCertificate(rand.Reader, caTmpl, caTmpl, &caKey.PublicKey, caKey)
	if err != nil {
		return nil, leaf, err
	}
	caCert, err := x509.ParseCertificate(caDER)
	if err != nil {
		return nil, leaf, err
	}
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, leaf, err
	}
	tmpl := &x509.Certificate{
		SerialNumber: big.NewInt(2),
		Subject:      pkix.Name{CommonName: "localhost"},
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().Add(24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		// manager.test.invalid：经 CONNECT 代理访问时使用的（并不存在的）"管理后端域名"
		DNSNames: []string{"localhost", "manager.test.invalid"},
		IPAddresses:  []net.IP{net.IPv4(127, 0, 0, 1), net.IPv6loopback},
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, caCert, &key.PublicKey, caKey)
	if err != nil {
		return nil, leaf, err
	}
	caPEM = pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: caDER})
	leaf = tls.Certificate{Certificate: [][]byte{der}, PrivateKey: key}
	return caPEM, leaf, nil
}
