#!/usr/bin/env python3
"""Helper for OpenWrt GitHub Actions matrix generation and Release notes."""

import argparse
import json
import os
import re
import sys
from pathlib import Path


def load_targets(path: Path) -> dict:
    with path.open("r", encoding="utf-8") as f:
        return json.load(f)


def parse_filter(raw: str) -> set[str]:
    if not raw or not raw.strip():
        return set()
    return {tok for tok in re.split(r"[\s,]+", raw.strip()) if tok}


def cmd_matrix(args: argparse.Namespace) -> None:
    data = load_targets(Path(args.targets))
    ver_filter = parse_filter(args.versions)
    arch_filter = parse_filter(args.arches)

    include = []
    for entry in data["versions"]:
        series = entry["series"]
        if ver_filter and series not in ver_filter and entry["release"] not in ver_filter:
            continue
        arches = [a for a in entry["arches"] if not arch_filter or a in arch_filter]
        if not arches:
            continue
        luci_arch = entry.get("luci_arch", "x86_64")
        if luci_arch not in arches:
            luci_arch = arches[0]
        for arch in arches:
            include.append(
                {
                    "series": series,
                    "release": entry["release"],
                    "arch": arch,
                    "format": entry["format"],
                    "build_luci": "1" if arch == luci_arch else "0",
                }
            )

    if not include:
        print("ERROR: matrix filter matched zero OpenWrt targets", file=sys.stderr)
        sys.exit(1)

    print(json.dumps({"include": include}, separators=(",", ":")))


def cmd_notes(args: argparse.Namespace) -> None:
    data = load_targets(Path(args.targets))
    dist = Path(args.dist)
    files = sorted(
        p.name for p in dist.iterdir() if p.is_file() and (p.name.endswith(".ipk") or p.name.endswith(".apk"))
    )

    by_series: dict[str, dict[str, list[str]]] = {}
    for fname in files:
        m = re.match(r"^([^_]+)_([^_]+)_openwrt-([0-9]+\.[0-9]+)_(.+)\.(ipk|apk)$", fname)
        if not m:
            continue
        pkg, _ver, series, arch, _ext = m.groups()
        bucket = by_series.setdefault(series, {"gateway": [], "luci": [], "arches": []})
        if pkg == "gateway-c":
            bucket["gateway"].append(fname)
            bucket["arches"].append(arch)
        else:
            bucket["luci"].append(fname)

    meta_by_series = {v["series"]: v for v in data["versions"]}

    lines: list[str] = []
    lines.append(f"## gateway-c OpenWrt Packages ({args.pkg_version})")
    lines.append("")
    lines.append(f"- **Commit**: `{args.commit}`")
    lines.append(f"- **Packages**: `{len(files)}` files (`gateway-c` + `luci-app-gateway-c` + LuCI i18n: `zh-cn`, `zh-tw`, `ja`, `ko`)")
    lines.append("")
    lines.append("### Supported OpenWrt Versions")
    lines.append("")
    lines.append("| OpenWrt | SDK Release | Format | OpenSSL | Architectures | LuCI Packages |")
    lines.append("| --- | --- | --- | --- | ---: | ---: |")

    for entry in reversed(data["versions"]):
        series = entry["series"]
        bucket = by_series.get(series)
        if not bucket:
            continue
        lines.append(
            f"| OpenWrt {series} | `{entry['release']}` | `.{entry['format']}` | "
            f"OpenSSL {entry['openssl']} | {len(bucket['arches'])} | {len(bucket['luci'])} |"
        )

    lines.append("")
    lines.append("### Filename Convention")
    lines.append("")
    lines.append("- Gateway binary & service: `gateway-c_<version>_openwrt-<series>_<arch>.<ipk|apk>`")
    lines.append("- LuCI Web UI (arch-independent): `luci-app-gateway-c_<version>_openwrt-<series>_all.<ipk|apk>`")
    lines.append("- LuCI translations (optional): `luci-i18n-gateway-c-<lang>_<version>_openwrt-<series>_all.<ipk|apk>`")
    lines.append("")
    lines.append("### Installation")
    lines.append("")
    lines.append("1. Check your router's OpenWrt version and CPU architecture:")
    lines.append("")
    lines.append("```sh")
    lines.append("cat /etc/openwrt_release")
    lines.append("# OpenWrt 21.02 - 24.10 (opkg):")
    lines.append("opkg print-architecture")
    lines.append("# OpenWrt 25.12+ (apk):")
    lines.append("apk --print-arch")
    lines.append("```")
    lines.append("")
    lines.append("2. Download the matching `gateway-c`, `luci-app-gateway-c`, and optional language pack, then install:")
    lines.append("")
    lines.append("```sh")
    lines.append("# OpenWrt 21.02 / 22.03 / 23.05 / 24.10 (.ipk)")
    lines.append("opkg update")
    lines.append("opkg install gateway-c_*_openwrt-<series>_<arch>.ipk luci-app-gateway-c_*_openwrt-<series>_all.ipk")
    lines.append("# Optional Simplified Chinese LuCI translation:")
    lines.append("opkg install luci-i18n-gateway-c-zh-cn_*_openwrt-<series>_all.ipk")
    lines.append("")
    lines.append("# OpenWrt 25.12 (.apk)")
    lines.append("apk update")
    lines.append("apk add --allow-untrusted gateway-c_*_openwrt-25.12_<arch>.apk luci-app-gateway-c_*_openwrt-25.12_all.apk")
    lines.append("# Optional Simplified Chinese LuCI translation:")
    lines.append("apk add --allow-untrusted luci-i18n-gateway-c-zh-cn_*_openwrt-25.12_all.apk")
    lines.append("```")
    lines.append("")
    lines.append("After installation, open **Services -> OpenIoTHub** in LuCI and scan the QR code with the OpenIoTHub app.")
    lines.append("")
    lines.append("### Architectures Included")
    lines.append("")
    for entry in reversed(data["versions"]):
        series = entry["series"]
        bucket = by_series.get(series)
        if not bucket:
            continue
        meta = meta_by_series[series]
        arch_list = ", ".join(f"`{a}`" for a in sorted(bucket["arches"]))
        lines.append(f"<details>")
        lines.append(f"<summary>OpenWrt {series} ({meta['release']}, .{meta['format']}) — {len(bucket['arches'])} architectures</summary>")
        lines.append("")
        lines.append(arch_list)
        lines.append("")
        lines.append("</details>")
        lines.append("")

    out_text = "\n".join(lines).rstrip() + "\n"
    if args.out:
        Path(args.out).write_text(out_text, encoding="utf-8")
    else:
        sys.stdout.write(out_text)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_mat = sub.add_parser("matrix", help="Emit GitHub Actions matrix JSON")
    p_mat.add_argument("--targets", required=True)
    p_mat.add_argument("--versions", default="")
    p_mat.add_argument("--arches", default="")
    p_mat.set_defaults(func=cmd_matrix)

    p_notes = sub.add_parser("notes", help="Generate GitHub Release notes Markdown")
    p_notes.add_argument("--targets", required=True)
    p_notes.add_argument("--dist", required=True)
    p_notes.add_argument("--pkg-version", required=True)
    p_notes.add_argument("--commit", required=True)
    p_notes.add_argument("--out", default="")
    p_notes.set_defaults(func=cmd_notes)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
