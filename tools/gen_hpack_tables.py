#!/usr/bin/env python3
"""生成 src/core/oih_hpack_tables.h：HPACK（RFC 7541）的静态表与 Huffman 解码树。

数据取自 golang.org/x/net/http2/hpack 的源码（tables.go / static_table.go），
避免手抄 RFC 附录里的 257 个码字：

    python3 tools/gen_hpack_tables.py "$(go env GOMODCACHE)/golang.org/x/net@v0.57.0/http2/hpack" \
        > src/core/oih_hpack_tables.h

生成结果已随源码提交，正常构建不需要运行本脚本。tests/test_hpack.c 用 RFC 7541 附录 C 的例子
与 Go 编码器产生的向量（tests/vectors/hpack_vectors.h）独立校验这些表。
"""
import re
import sys


def parse_array(text, name):
    m = re.search(r"var %s = \[256\]uint\d+\{(.*?)\n\}" % name, text, re.S)
    if not m:
        raise SystemExit("cannot find %s" % name)
    body = re.sub(r"//.*", "", m.group(1))
    vals = [int(v, 0) for v in re.findall(r"0x[0-9a-fA-F]+|\d+", body)]
    if len(vals) != 256:
        raise SystemExit("%s: expected 256 values, got %d" % (name, len(vals)))
    return vals


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    src = sys.argv[1]
    tables = open(src + "/tables.go", encoding="utf-8").read()
    static = open(src + "/static_table.go", encoding="utf-8").read()

    codes = parse_array(tables, "huffmanCodes")
    lens = parse_array(tables, "huffmanCodeLen")
    # EOS（符号 256）：30 个 1（RFC 7541 附录 B）
    codes.append(0x3FFFFFFF)
    lens.append(30)

    # 二叉解码树：tree[节点][位] > 0 为子节点下标；<= 0 为叶子，符号 = -值（EOS 为 -256）；
    # 符号 0 的叶子无法与"空"区分，所以叶子统一存 -(符号 + 1)。
    tree = [[0, 0]]
    for sym, (code, n) in enumerate(zip(codes, lens)):
        node = 0
        for i in range(n - 1, -1, -1):
            bit = (code >> i) & 1
            if i == 0:
                if tree[node][bit] != 0:
                    raise SystemExit("code collision at symbol %d" % sym)
                tree[node][bit] = -(sym + 1)
            else:
                if tree[node][bit] == 0:
                    tree.append([0, 0])
                    tree[node][bit] = len(tree) - 1
                elif tree[node][bit] < 0:
                    raise SystemExit("prefix violation at symbol %d" % sym)
                node = tree[node][bit]
    for i, (a, b) in enumerate(tree):
        if a == 0 or b == 0:
            raise SystemExit("incomplete tree at node %d" % i)
    if len(tree) != 256:
        raise SystemExit("unexpected tree size %d" % len(tree))

    ents = re.findall(r'\{Name: "([^"]*)", Value: "([^"]*)", Sensitive: false\}', static)
    if len(ents) != 61:
        raise SystemExit("expected 61 static entries, got %d" % len(ents))

    out = []
    out.append("/*")
    out.append(" * HPACK（RFC 7541）的静态表（附录 A）与 Huffman 解码树（附录 B）。")
    out.append(" * 由 tools/gen_hpack_tables.py 从 golang.org/x/net/http2/hpack 的源码生成，请勿手工修改。")
    out.append(" */")
    out.append("#ifndef OIH_HPACK_TABLES_H")
    out.append("#define OIH_HPACK_TABLES_H")
    out.append("")
    out.append("#include <stdint.h>")
    out.append("")
    out.append("#define OIH_HPACK_STATIC_COUNT 61")
    out.append("")
    out.append("/* 静态表：下标 0 对应 HPACK 索引 1 */")
    out.append("static const struct {")
    out.append("    const char *name;")
    out.append("    const char *value;")
    out.append("} k_hpack_static[OIH_HPACK_STATIC_COUNT] = {")
    for name, value in ents:
        out.append('    { "%s", "%s" },' % (name, value))
    out.append("};")
    out.append("")
    out.append("/* Huffman 解码树：从节点 0 出发逐位下行。值 > 0 是子节点下标；值 < 0 是叶子，")
    out.append(" * 符号为 -(值 + 1)（256 是 EOS，出现在数据里属于编码错误）。 */")
    out.append("#define OIH_HPACK_HUFF_NODES 256")
    out.append("#define OIH_HPACK_HUFF_EOS 256")
    out.append("static const int16_t k_hpack_huff_tree[OIH_HPACK_HUFF_NODES][2] = {")
    line = "   "
    for a, b in tree:
        item = " { %d, %d }," % (a, b)
        if len(line) + len(item) > 110:
            out.append(line)
            line = "   "
        line += item
    out.append(line)
    out.append("};")
    out.append("")
    out.append("#endif /* OIH_HPACK_TABLES_H */")
    sys.stdout.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
