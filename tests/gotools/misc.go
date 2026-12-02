package main

import (
	"bufio"
	"encoding/base64"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
)

// fakeGatewayToken 生成一个指向 host:port 的网关 JWT。网关不校验签名（PROTOCOL §4），签名段随意。
func fakeGatewayToken(runID, host string, port int) string {
	claims := fmt.Sprintf(`{"RunId":%q,"Host":%q,"TcpPort":%d,"KcpPort":%d,"TlsPort":0,"GrpcPort":0,`+
		`"UDPApiPort":0,"KCPApiPort":0,"Permission":["gateway"],"Txts":{},"nbf":1,"exp":4102444800}`,
		runID, host, port, port)
	return "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9." + base64.RawURLEncoding.EncodeToString([]byte(claims)) + ".c2ln"
}

// tokenCmd 打印一个测试用的网关 token。
func tokenCmd(args []string) error {
	fs := flag.NewFlagSet("token", flag.ExitOnError)
	runID := fs.String("run-id", "6ba7b810-9dad-11d1-80b4-00c04fd430c8", "RunId claim")
	host := fs.String("host", "127.0.0.1", "Host claim")
	port := fs.Int("port", 9, "TcpPort claim")
	fs.Parse(args)
	fmt.Println(fakeGatewayToken(*runID, *host, *port))
	return nil
}

// freePort 打印一个当前空闲的本机 TCP 端口。
func freePort() error {
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return err
	}
	defer l.Close()
	fmt.Println(l.Addr().(*net.TCPAddr).Port)
	return nil
}

// connectProxy 是一个最小的 HTTP CONNECT 代理：无论客户端请求连到哪里，都把隧道接到 -to 指定的地址，
// 并把收到的 CONNECT 目标逐行记到 <dir>/proxy-targets。用来验证网关经 HTTPS_PROXY 访问管理后端的路径
// （测试里的"管理后端域名"并不存在，流量只在本机回环上）。就绪后写出 <dir>/proxy-addr。
func connectProxy(args []string) error {
	fs := flag.NewFlagSet("connect-proxy", flag.ExitOnError)
	dir := fs.String("dir", ".", "output directory for proxy-addr / proxy-targets")
	to := fs.String("to", "", "address every tunnel is connected to")
	fs.Parse(args)
	if *to == "" {
		return fmt.Errorf("-to is required")
	}
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(*dir, "proxy-addr"), []byte(l.Addr().String()), 0644); err != nil {
		return err
	}
	for {
		c, err := l.Accept()
		if err != nil {
			return err
		}
		go func(c net.Conn) {
			defer c.Close()
			br := bufio.NewReader(c)
			req, err := http.ReadRequest(br)
			if err != nil || req.Method != http.MethodConnect {
				fmt.Fprint(c, "HTTP/1.1 405 Method Not Allowed\r\n\r\n")
				return
			}
			if f, err := os.OpenFile(filepath.Join(*dir, "proxy-targets"), os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0644); err == nil {
				fmt.Fprintln(f, strings.TrimSpace(req.Host))
				f.Close()
			}
			up, err := net.Dial("tcp", *to)
			if err != nil {
				fmt.Fprint(c, "HTTP/1.1 502 Bad Gateway\r\n\r\n")
				return
			}
			defer up.Close()
			fmt.Fprint(c, "HTTP/1.1 200 Connection established\r\n\r\n")
			go io.Copy(up, br)
			io.Copy(c, up)
		}(c)
	}
}
