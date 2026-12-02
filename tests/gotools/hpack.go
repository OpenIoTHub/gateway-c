package main

import (
	"bufio"
	"bytes"
	"fmt"
	"math/rand"
	"os"

	"golang.org/x/net/http2/hpack"
)

// hpackVectors 用 golang.org/x/net/http2/hpack 生成 tests/vectors/hpack_vectors.h：
//
//   - Huffman 字符串：每个字节值单独一条、256 个字节值连成一条、若干随机串；
//   - 头部块序列：同一个（有状态的）编码器连续编码多个头部列表，覆盖索引字段、
//     带增量索引的字面量、Huffman、动态表淘汰与表大小更新。
//
// C 端的解码器必须按顺序解出完全相同的头部列表。
func hpackVectors() error {
	w := bufio.NewWriter(os.Stdout)
	defer w.Flush()
	rng := rand.New(rand.NewSource(20261202))

	fmt.Fprintln(w, "/*")
	fmt.Fprintln(w, " * HPACK 测试向量：由 tests/gotools（golang.org/x/net/http2/hpack）生成，请勿手工修改。")
	fmt.Fprintln(w, " *   cd tests/gotools && go run . hpack-vectors > ../vectors/hpack_vectors.h")
	fmt.Fprintln(w, " */")
	fmt.Fprintln(w, "#ifndef OIH_HPACK_VECTORS_H")
	fmt.Fprintln(w, "#define OIH_HPACK_VECTORS_H")
	fmt.Fprintln(w)
	fmt.Fprintln(w, "#include <stddef.h>")
	fmt.Fprintln(w, "#include <stdint.h>")
	fmt.Fprintln(w)

	// ---- Huffman 字符串 ----
	var plains [][]byte
	for b := 0; b < 256; b++ {
		plains = append(plains, []byte{byte(b)})
	}
	all := make([]byte, 256)
	for i := range all {
		all[i] = byte(i)
	}
	plains = append(plains, all, []byte{}, []byte("www.example.com"), []byte("application/grpc"))
	for i := 0; i < 40; i++ {
		s := make([]byte, 1+rng.Intn(300))
		rng.Read(s)
		if i%2 == 0 { // 一半偏向可打印字符（短码字）
			for k := range s {
				s[k] = byte(' ' + int(s[k])%95)
			}
		}
		plains = append(plains, s)
	}
	for i, p := range plains {
		writeBytes(w, fmt.Sprintf("k_huff_plain_%d", i), p)
		writeBytes(w, fmt.Sprintf("k_huff_coded_%d", i), hpack.AppendHuffmanString(nil, string(p)))
	}
	fmt.Fprintln(w, "typedef struct {")
	fmt.Fprintln(w, "    const uint8_t *plain;")
	fmt.Fprintln(w, "    size_t plain_len;")
	fmt.Fprintln(w, "    const uint8_t *coded;")
	fmt.Fprintln(w, "    size_t coded_len;")
	fmt.Fprintln(w, "} hpack_huff_vector_t;")
	fmt.Fprintln(w)
	fmt.Fprintf(w, "static const hpack_huff_vector_t k_huff_vectors[%d] = {\n", len(plains))
	for i, p := range plains {
		coded := hpack.AppendHuffmanString(nil, string(p))
		fmt.Fprintf(w, "    { k_huff_plain_%d, %d, k_huff_coded_%d, %d },\n", i, len(p), i, len(coded))
	}
	fmt.Fprintln(w, "};")
	fmt.Fprintln(w)

	// ---- 头部块序列 ----
	type block struct {
		tableSize uint32 // 解码这个块之前，解码端允许的动态表上限（SETTINGS_HEADER_TABLE_SIZE）
		fields    []hpack.HeaderField
	}
	grpcReq := func(path, extra string) []hpack.HeaderField {
		f := []hpack.HeaderField{
			{Name: ":method", Value: "POST"},
			{Name: ":scheme", Value: "http"},
			{Name: ":path", Value: path},
			{Name: ":authority", Value: "127.0.0.1:55443"},
			{Name: "content-type", Value: "application/grpc"},
			{Name: "user-agent", Value: "grpc-go/1.77.0"},
			{Name: "te", Value: "trailers"},
			{Name: "grpc-accept-encoding", Value: "gzip"},
		}
		if extra != "" {
			f = append(f, hpack.HeaderField{Name: "x-extra", Value: extra})
		}
		return f
	}
	randomFields := func(n int) []hpack.HeaderField {
		var f []hpack.HeaderField
		for i := 0; i < n; i++ {
			name := make([]byte, 1+rng.Intn(20))
			for k := range name {
				name[k] = byte('a' + rng.Intn(26))
			}
			value := make([]byte, rng.Intn(120))
			rng.Read(value)
			if rng.Intn(2) == 0 {
				for k := range value {
					value[k] = byte(' ' + int(value[k])%95)
				}
			}
			f = append(f, hpack.HeaderField{Name: string(name), Value: string(value), Sensitive: rng.Intn(5) == 0})
		}
		return f
	}
	blocks := []block{
		{4096, grpcReq("/pb.GatewayLoginManager/CheckGatewayLoginStatus", "")},
		{4096, grpcReq("/pb.GatewayLoginManager/CheckGatewayLoginStatus", "")}, // 全部命中动态表
		{4096, grpcReq("/pb.GatewayLoginManager/LoginServerByToken", "网关")},
		{4096, randomFields(30)}, // 触发淘汰
		{4096, grpcReq("/pb.GatewayLoginManager/CheckGatewayLoginStatus", "after-eviction")},
		{256, randomFields(8)}, // 表上限调小：块以表大小更新指令开头
		{256, grpcReq("/a", "b")},
		{0, randomFields(5)}, // 关闭动态表
		{0, grpcReq("/a", "b")},
		{4096, randomFields(12)}, // 再调大
		{4096, grpcReq("/pb.GatewayLoginManager/LoginServerByToken", "")},
		{4096, []hpack.HeaderField{{Name: "empty-value", Value: ""}, {Name: "set-cookie", Value: "a=b"}, {Name: ":status", Value: "200"}}},
	}
	var buf bytes.Buffer
	enc := hpack.NewEncoder(&buf)
	var current uint32 = 4096
	for i, b := range blocks {
		buf.Reset()
		if b.tableSize != current {
			enc.SetMaxDynamicTableSizeLimit(b.tableSize)
			enc.SetMaxDynamicTableSize(b.tableSize)
			current = b.tableSize
		}
		for _, f := range b.fields {
			if err := enc.WriteField(f); err != nil {
				return err
			}
		}
		writeBytes(w, fmt.Sprintf("k_hpack_block_%d", i), buf.Bytes())
		for k, f := range b.fields {
			writeBytes(w, fmt.Sprintf("k_hpack_block_%d_n%d", i, k), []byte(f.Name))
			writeBytes(w, fmt.Sprintf("k_hpack_block_%d_v%d", i, k), []byte(f.Value))
		}
		fmt.Fprintf(w, "static const hpack_vec_field_t k_hpack_block_%d_fields[%d] = {\n", i, len(b.fields))
		for k, f := range b.fields {
			fmt.Fprintf(w, "    { k_hpack_block_%d_n%d, %d, k_hpack_block_%d_v%d, %d },\n", i, k, len(f.Name), i, k, len(f.Value))
		}
		fmt.Fprintln(w, "};")
		fmt.Fprintln(w)
	}
	fmt.Fprintf(w, "static const hpack_vec_block_t k_hpack_blocks[%d] = {\n", len(blocks))
	for i, b := range blocks {
		fmt.Fprintf(w, "    { %d, k_hpack_block_%d, sizeof(k_hpack_block_%d), k_hpack_block_%d_fields, %d },\n",
			b.tableSize, i, i, i, len(b.fields))
	}
	fmt.Fprintln(w, "};")
	fmt.Fprintln(w)
	fmt.Fprintln(w, "#endif /* OIH_HPACK_VECTORS_H */")
	return nil
}

var typesWritten bool

// writeBytes 输出一个 uint8_t 数组（空数组也占 1 个元素，避免零长数组）。
func writeBytes(w *bufio.Writer, name string, data []byte) {
	if !typesWritten && len(name) > 13 && name[:13] == "k_hpack_block" {
		typesWritten = true
		fmt.Fprintln(w, "typedef struct {")
		fmt.Fprintln(w, "    const uint8_t *name;")
		fmt.Fprintln(w, "    size_t nlen;")
		fmt.Fprintln(w, "    const uint8_t *value;")
		fmt.Fprintln(w, "    size_t vlen;")
		fmt.Fprintln(w, "} hpack_vec_field_t;")
		fmt.Fprintln(w)
		fmt.Fprintln(w, "typedef struct {")
		fmt.Fprintln(w, "    uint32_t table_size; /* 解码这个块时本端允许的动态表上限 */")
		fmt.Fprintln(w, "    const uint8_t *block;")
		fmt.Fprintln(w, "    size_t block_len;")
		fmt.Fprintln(w, "    const hpack_vec_field_t *fields;")
		fmt.Fprintln(w, "    size_t n_fields;")
		fmt.Fprintln(w, "} hpack_vec_block_t;")
		fmt.Fprintln(w)
	}
	n := len(data)
	if n == 0 {
		n = 1
	}
	fmt.Fprintf(w, "static const uint8_t %s[%d] = {", name, n)
	if len(data) == 0 {
		fmt.Fprint(w, " 0 ")
	}
	for i, b := range data {
		if i%20 == 0 {
			fmt.Fprint(w, "\n   ")
		}
		fmt.Fprintf(w, " 0x%02x,", b)
	}
	if len(data) > 0 {
		fmt.Fprintln(w)
	}
	fmt.Fprintln(w, "};")
}
