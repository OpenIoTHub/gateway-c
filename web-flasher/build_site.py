#!/usr/bin/env python3
"""把网页刷机页面和各芯片的固件拼成一个可以直接托管的静态站点。

    python3 web-flasher/build_site.py --firmware dist/firmware --out dist/site

--firmware 是 esp-idf/tools/build-firmware.sh 的输出目录（每个芯片一个子目录，里面有 info.json）。
输出：

    <out>/index.html style.css app.js      本目录的页面
    <out>/vendor/esp-web-tools/            刷机组件（从 npm 的发布包里取 dist/web，版本和校验值固定）
    <out>/firmware/<芯片>/…                 固件文件
    <out>/firmware/manifest.json           ESP Web Tools 的清单：按芯片型号选固件
    <out>/firmware/index.json              页面上的版本信息与下载表

只用标准库。--esp-web-tools 给一个已下载的 tgz 时不访问网络。
"""
import argparse
import base64
import hashlib
import io
import json
import shutil
import sys
import tarfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
PAGE_FILES = ["index.html", "style.css", "app.js", "i18n.js"]

# 刷机组件。升级时两项一起改：npm view esp-web-tools@<版本> dist.integrity
ESP_WEB_TOOLS_VERSION = "10.5.2"
ESP_WEB_TOOLS_INTEGRITY = (
    "sha512-i5qsHv1bnrb/9gmKEN7qIaDTMOMy6OctrgFVXStrU2s79erY2Z7IKydveNk0eDhQTarfwyR4eXspOUIF6kYawg=="
)
ESP_WEB_TOOLS_URL = (
    f"https://registry.npmjs.org/esp-web-tools/-/esp-web-tools-{ESP_WEB_TOOLS_VERSION}.tgz"
)

# 页面上的排列顺序；不在表里的芯片排在后面
CHIP_ORDER = ["esp32", "esp32s2", "esp32s3", "esp32s31", "esp32c3", "esp32c6", "esp32c61", "esp32c5", "esp32p4"]


def vendor_esp_web_tools(dest: Path, tgz: Path | None) -> None:
    if tgz is not None:
        data = tgz.read_bytes()
    else:
        print(f"下载 {ESP_WEB_TOOLS_URL}")
        with urllib.request.urlopen(ESP_WEB_TOOLS_URL, timeout=60) as resp:
            data = resp.read()
    digest = "sha512-" + base64.b64encode(hashlib.sha512(data).digest()).decode()
    if digest != ESP_WEB_TOOLS_INTEGRITY:
        sys.exit(f"esp-web-tools {ESP_WEB_TOOLS_VERSION} 校验值不符：{digest}")

    dest.mkdir(parents=True)
    prefix = "package/dist/web/"
    count = 0
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
        for member in tar.getmembers():
            name = member.name
            if not member.isfile() or not name.startswith(prefix):
                continue
            rel = name[len(prefix):]
            if "/" in rel or not rel.endswith(".js"):
                continue
            (dest / rel).write_bytes(tar.extractfile(member).read())
            count += 1
        (dest / "LICENSE").write_bytes(tar.extractfile("package/LICENSE").read())
    if not (dest / "install-button.js").is_file():
        sys.exit("esp-web-tools 的发布包里没有 dist/web/install-button.js")
    print(f"esp-web-tools {ESP_WEB_TOOLS_VERSION}：{count} 个文件")


def load_chips(firmware: Path) -> list[dict]:
    chips = []
    for info_path in sorted(firmware.glob("*/info.json")):
        info = json.loads(info_path.read_text(encoding="utf-8"))
        if info["chip"] != info_path.parent.name:
            sys.exit(f"{info_path}: chip 与目录名不一致")
        for part in [*info["parts"], info["app"], info["factory"]]:
            if not (info_path.parent / part["path"]).is_file():
                sys.exit(f"{info_path.parent}: 缺少 {part['path']}")
        chips.append(info)
    if not chips:
        sys.exit(f"{firmware} 下没有任何 <芯片>/info.json")
    chips.sort(key=lambda c: (CHIP_ORDER.index(c["chip"]) if c["chip"] in CHIP_ORDER else len(CHIP_ORDER),
                              c["chip"]))
    versions = {c["version"] for c in chips}
    if len(versions) != 1:
        sys.exit(f"各芯片的固件版本不一致：{sorted(versions)}")
    return chips


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--firmware", required=True, type=Path, help="build-firmware.sh 的输出目录")
    ap.add_argument("--out", required=True, type=Path, help="站点输出目录（会先清空）")
    ap.add_argument("--repo", default="https://github.com/OpenIoTHub/gateway-c", help="页面上的源码链接")
    ap.add_argument("--esp-web-tools", type=Path, metavar="TGZ", help="已下载的 esp-web-tools 发布包，给了就不联网")
    args = ap.parse_args()

    chips = load_chips(args.firmware)
    out: Path = args.out
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    for name in PAGE_FILES:
        shutil.copy2(HERE / name, out / name)
    vendor_esp_web_tools(out / "vendor" / "esp-web-tools", args.esp_web_tools)

    fw_out = out / "firmware"
    for chip in chips:
        shutil.copytree(args.firmware / chip["chip"], fw_out / chip["chip"])

    version = chips[0]["version"]
    commit = next((c["commit"] for c in chips if c.get("commit")), "")
    # 发布版本已经是「日期-短提交号」时不再重复拼一次
    short = commit[:7] if commit else ""
    shown = f"{version}+{short}" if short and short not in version else version
    manifest = {
        "name": "OpenIoTHub Gateway",
        "version": shown,
        # 让用户自己决定要不要先擦除：不擦除时 NVS 里的 Wi-Fi 与网关配置保留
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": c["chipFamily"],
                "parts": [{"path": f"{c['chip']}/{p['path']}", "offset": p["offset"]} for p in c["parts"]],
            }
            for c in chips
        ],
    }
    index = {
        "name": "gateway-c",
        "version": version,
        "commit": commit,
        "built": max(c["built"] for c in chips),
        "repo": args.repo,
        "chips": chips,
    }
    for name, doc in (("manifest.json", manifest), ("index.json", index)):
        (fw_out / name).write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    total = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"站点 → {out}（{len(chips)} 个芯片：{' '.join(c['chip'] for c in chips)}；共 {total / 1024 / 1024:.1f} MB）")


if __name__ == "__main__":
    main()
