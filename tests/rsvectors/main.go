// rsvectors 生成 gateway-c 单元测试用的测试向量（C 头文件），直接调用现网协议栈使用的 Go 库：
//
//   - klauspost/reedsolomon：(10,3) 等参数的编码矩阵，以及固定输入下的校验分片；
//   - xtaci/kcp-go：按 SetYamuxConn 的参数创建会话，抓取它实际发到 UDP 上的报文
//     （含 FEC 头、size 字段与 Reed-Solomon 校验分片）。
//
// 用法（在本目录下）：
//
//	go run . -o ../vectors/rs_vectors.h
//
// 生成的头文件已入库，日常构建与 ctest 不依赖 Go；升级 kcp-go / reedsolomon 版本后重新生成即可。
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"log"
	"math/rand"
	"net"
	"os"
	"time"

	"github.com/klauspost/reedsolomon"
	"github.com/xtaci/kcp-go/v5"
)

func cArray(w *bytes.Buffer, name string, data []byte) {
	fmt.Fprintf(w, "static const uint8_t %s[%d] = {", name, len(data))
	for i, b := range data {
		if i%16 == 0 {
			w.WriteString("\n    ")
		}
		fmt.Fprintf(w, "0x%02x,", b)
		if i%16 != 15 && i != len(data)-1 {
			w.WriteString(" ")
		}
	}
	w.WriteString("\n};\n\n")
}

// matrix 通过"第 c 个数据分片为单位向量"的方式探测出校验行（库不直接暴露矩阵）。
func matrix(data, parity int) []byte {
	enc, err := reedsolomon.New(data, parity)
	if err != nil {
		log.Fatal(err)
	}
	out := make([]byte, parity*data)
	for c := 0; c < data; c++ {
		shards := make([][]byte, data+parity)
		for i := range shards {
			shards[i] = make([]byte, 1)
		}
		shards[c][0] = 1
		if err := enc.Encode(shards); err != nil {
			log.Fatal(err)
		}
		for p := 0; p < parity; p++ {
			out[p*data+c] = shards[data+p][0]
		}
	}
	return out
}

func encodeCase(w *bytes.Buffer, name string, data, parity, size int, seed int64) {
	enc, err := reedsolomon.New(data, parity)
	if err != nil {
		log.Fatal(err)
	}
	rng := rand.New(rand.NewSource(seed))
	shards := make([][]byte, data+parity)
	for i := range shards {
		shards[i] = make([]byte, size)
		if i < data {
			rng.Read(shards[i])
		}
	}
	if err := enc.Encode(shards); err != nil {
		log.Fatal(err)
	}
	var flat []byte
	for _, s := range shards {
		flat = append(flat, s...)
	}
	fmt.Fprintf(w, "/* reedsolomon.New(%d, %d)：%d 个分片 × %d 字节（前 %d 个为数据，后 %d 个为校验） */\n",
		data, parity, data+parity, size, data, parity)
	fmt.Fprintf(w, "#define %s_DATA %d\n#define %s_PARITY %d\n#define %s_SIZE %d\n", name, data, name, parity, name, size)
	cArray(w, name, flat)
}

// captureKCP 抓取 kcp-go 会话发出的前 n 个 UDP 报文。
func captureKCP(n int) [][]byte {
	sink, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		log.Fatal(err)
	}
	defer sink.Close()

	conn, err := kcp.DialWithOptions(sink.LocalAddr().String(), nil, 10, 3)
	if err != nil {
		log.Fatal(err)
	}
	defer conn.Close()
	// 与 libs/utils/net/mux.go 的 SetYamuxConn 相同
	conn.SetStreamMode(true)
	conn.SetWriteDelay(false)
	conn.SetNoDelay(0, 100, 1, 1)
	conn.SetWindowSize(128, 256)
	conn.SetMtu(1350)
	conn.SetACKNoDelay(true)

	// 20 次长度各异的写入 → 20 个数据分片 + 2 组校验分片
	rng := rand.New(rand.NewSource(20240829))
	sizes := []int{1, 17, 1318, 600, 3, 1200, 64, 999, 1318, 250, 5, 1300, 77, 512, 1024, 9, 1318, 333, 128, 700}
	go func() {
		for _, sz := range sizes {
			buf := make([]byte, sz)
			rng.Read(buf)
			if _, err := conn.Write(buf); err != nil {
				log.Fatal(err)
			}
		}
	}()

	var pkts [][]byte
	buf := make([]byte, 2048)
	for len(pkts) < n {
		sink.SetReadDeadline(time.Now().Add(150 * time.Millisecond))
		m, _, err := sink.ReadFromUDP(buf)
		if err != nil {
			log.Fatalf("captured only %d packets before the first retransmission: %v", len(pkts), err)
		}
		pkts = append(pkts, append([]byte(nil), buf[:m]...))
	}
	return pkts
}

func main() {
	out := flag.String("o", "rs_vectors.h", "output header")
	flag.Parse()

	var w bytes.Buffer
	w.WriteString("/*\n * 由 tests/rsvectors（Go）生成，请勿手工修改。\n" +
		" * 来源：klauspost/reedsolomon v1.9.13、xtaci/kcp-go v5.6.1（与 libs/utils 使用的版本一致）。\n */\n")
	w.WriteString("#ifndef OIH_RS_VECTORS_H\n#define OIH_RS_VECTORS_H\n\n#include <stdint.h>\n\n")

	w.WriteString("/* 编码矩阵的校验行（parity 行 × data 列，按行存放） */\n")
	cArray(&w, "rs_matrix_10_3", matrix(10, 3))
	cArray(&w, "rs_matrix_4_2", matrix(4, 2))
	cArray(&w, "rs_matrix_17_3", matrix(17, 3))
	cArray(&w, "rs_matrix_1_1", matrix(1, 1))

	encodeCase(&w, "rs_case_10_3", 10, 3, 257, 1)
	encodeCase(&w, "rs_case_4_2", 4, 2, 64, 2)
	encodeCase(&w, "rs_case_17_3", 17, 3, 33, 3)

	// kcp-go 实际发出的报文：10 个数据分片后跟 3 个校验分片，共两组
	pkts := captureKCP(26)
	for i, p := range pkts {
		typ := binary.LittleEndian.Uint16(p[4:])
		want := uint16(0xf1)
		if i%13 >= 10 {
			want = 0xf2
		}
		if typ != want || binary.LittleEndian.Uint32(p) != uint32(i) {
			log.Fatalf("packet %d: unexpected seqid/type (retransmission interleaved?) — rerun", i)
		}
	}
	w.WriteString("/* kcp-go 会话（FEC 10+3，SetYamuxConn 参数）实际发出的前 26 个 UDP 报文，依次拼接 */\n")
	fmt.Fprintf(&w, "#define KCPGO_PKT_COUNT %d\n", len(pkts))
	w.WriteString("static const uint16_t kcpgo_pkt_len[KCPGO_PKT_COUNT] = {")
	var flat []byte
	for i, p := range pkts {
		if i%13 == 0 {
			w.WriteString("\n    ")
		}
		fmt.Fprintf(&w, "%d, ", len(p))
		flat = append(flat, p...)
	}
	w.WriteString("\n};\n\n")
	cArray(&w, "kcpgo_pkt_data", flat)
	w.WriteString("#endif /* OIH_RS_VECTORS_H */\n")

	if err := os.WriteFile(*out, w.Bytes(), 0644); err != nil {
		log.Fatal(err)
	}
	fmt.Printf("wrote %s (%d bytes)\n", *out, w.Len())
}
