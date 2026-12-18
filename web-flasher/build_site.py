#!/usr/bin/env python3
"""把网页刷机页面和各芯片、各 Flash 规格的固件拼成一个可以直接托管的静态站点。

    python3 web-flasher/build_site.py --firmware dist/firmware --out dist/site

--firmware 是 esp-idf/tools/build-firmware.sh 的输出目录：
  - 4MB（单分区无 OTA，兼容路径）：<firmware>/<芯片>/info.json（也兼容 <firmware>/4mb/<芯片>/info.json）
  - 8MB / 16MB / 32MB / 64MB / 128MB（双 OTA）：<firmware>/<flash>/<芯片>/info.json

输出：

    <out>/index.html style.css app.js i18n.js        本目录的页面
    <out>/vendor/esp-web-tools/                      刷机组件（npm 发布包 dist/web，版本与校验值固定）
    <out>/firmware/<芯片>/…                           4MB 固件文件
    <out>/firmware/<flash>/<芯片>/…                   8MB/16MB/32MB/64MB/128MB 固件文件
    <out>/firmware/manifest.json                     默认（4MB）ESP Web Tools 清单
    <out>/firmware/manifest-<flash>.json             各 Flash 规格的 ESP Web Tools 清单
    <out>/firmware/index.json                        默认（4MB）版本信息与下载表（<= 16 KiB）
    <out>/firmware/index-<flash>.json                各 Flash 规格的版本信息与下载表（<= 16 KiB）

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

# 支持的 Flash 规格；4mb 放在 firmware/<芯片>/ 下且采用单分区（无 OTA，仅线刷）
FLASH_SPECS = [
    {"key": "4mb", "label": "4MB", "sizeMb": 4, "prefix": "", "ota": False, "otaSlot": "3.88 MB", "storageMb": 0},
    {"key": "8mb", "label": "8MB", "sizeMb": 8, "prefix": "8mb/", "ota": True, "otaSlot": "2×3.81 MB", "storageMb": 0},
    {"key": "16mb", "label": "16MB", "sizeMb": 16, "prefix": "16mb/", "ota": True, "otaSlot": "2×7.81 MB", "storageMb": 0},
    {"key": "32mb", "label": "32MB", "sizeMb": 32, "prefix": "32mb/", "ota": True, "otaSlot": "2×7.81 MB", "storageMb": 16},
    {"key": "64mb", "label": "64MB", "sizeMb": 64, "prefix": "64mb/", "ota": True, "otaSlot": "2×7.81 MB", "storageMb": 48},
    {"key": "128mb", "label": "128MB", "sizeMb": 128, "prefix": "128mb/", "ota": True, "otaSlot": "2×7.81 MB", "storageMb": 112},
]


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


def load_chips_in_dir(root: Path, spec: dict) -> list[tuple[Path, dict]]:
    if not root.is_dir():
        return []
    entries: list[tuple[Path, dict]] = []
    for info_path in sorted(root.glob("*/info.json")):
        info = json.loads(info_path.read_text(encoding="utf-8"))
        if info["chip"] != info_path.parent.name:
            sys.exit(f"{info_path}: chip 与目录名不一致")
        for part in [*info["parts"], info["app"], info["factory"]]:
            if not (info_path.parent / part["path"]).is_file():
                sys.exit(f"{info_path.parent}: 缺少 {part['path']}")
        info.setdefault("flashSize", spec["label"])
        info.setdefault("flashKey", spec["key"])
        info.setdefault("ota", spec["ota"])
        info.setdefault("storageMb", spec["storageMb"])
        entries.append((info_path.parent, info))
    entries.sort(
        key=lambda item: (
            CHIP_ORDER.index(item[1]["chip"]) if item[1]["chip"] in CHIP_ORDER else len(CHIP_ORDER),
            item[1]["chip"],
        )
    )
    return entries


def load_variants(firmware: Path) -> list[tuple[dict, list[tuple[Path, dict]]]]:
    found: list[tuple[dict, list[tuple[Path, dict]]]] = []
    for spec in FLASH_SPECS:
        if spec["key"] == "4mb":
            entries = load_chips_in_dir(firmware, spec)
            if not entries:
                entries = load_chips_in_dir(firmware / "4mb", spec)
        else:
            entries = load_chips_in_dir(firmware / spec["key"], spec)
        if entries:
            found.append((spec, entries))
    if not found:
        sys.exit(f"{firmware} 下没有任何 <芯片>/info.json 或 <flash>/<芯片>/info.json")
    versions = {info["version"] for _, entries in found for _, info in entries}
    if len(versions) != 1:
        sys.exit(f"各芯片的固件版本不一致：{sorted(versions)}")

    # 按实际构建出的变体反写每个芯片支持的 Flash 列表，保证页面与实际产物严格一致
    chip_flashes: dict[str, list[str]] = {}
    for spec, entries in found:
        for _, info in entries:
            chip_flashes.setdefault(info["chip"], []).append(spec["key"])
    for _, entries in found:
        for _, info in entries:
            info["supportedFlashes"] = chip_flashes[info["chip"]]
    return found


def build_manifest(spec: dict, chips: list[dict], shown_version: str) -> dict:
    prefix = spec["prefix"]
    return {
        "name": f"OpenIoTHub Gateway ({spec['label']})",
        "version": shown_version,
        # 让用户自己决定要不要先擦除：不擦除时 NVS 里的 Wi-Fi 与网关配置保留
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": c["chipFamily"],
                "parts": [{"path": f"{prefix}{c['chip']}/{p['path']}", "offset": p["offset"]} for p in c["parts"]],
            }
            for c in chips
        ],
    }


def build_index(
    spec: dict,
    chips: list[dict],
    version: str,
    commit: str,
    repo: str,
    flash_variants: list[dict],
) -> dict:
    return {
        "name": "gateway-c",
        "version": version,
        "commit": commit,
        "built": max(c["built"] for c in chips),
        "repo": repo,
        "flashSize": spec["label"],
        "flashKey": spec["key"],
        "ota": spec["ota"],
        "storageMb": spec["storageMb"],
        "pathPrefix": spec["prefix"],
        "flashVariants": flash_variants,
        "chips": chips,
    }


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--firmware", required=True, type=Path, help="build-firmware.sh 的输出目录")
    ap.add_argument("--out", required=True, type=Path, help="站点输出目录（会先清空）")
    ap.add_argument("--repo", default="https://github.com/OpenIoTHub/gateway-c", help="页面上的源码链接")
    ap.add_argument("--esp-web-tools", type=Path, metavar="TGZ", help="已下载的 esp-web-tools 发布包，给了就不联网")
    args = ap.parse_args()

    variants = load_variants(args.firmware)
    out: Path = args.out
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    for name in PAGE_FILES:
        shutil.copy2(HERE / name, out / name)
    vendor_esp_web_tools(out / "vendor" / "esp-web-tools", args.esp_web_tools)

    fw_out = out / "firmware"
    fw_out.mkdir(parents=True, exist_ok=True)

    all_infos = [info for _, entries in variants for _, info in entries]
    version = all_infos[0]["version"]
    commit = next((c["commit"] for c in all_infos if c.get("commit")), "")
    # 发布版本已经是「日期-短提交号」时不再重复拼一次
    short = commit[:7] if commit else ""
    shown = f"{version}+{short}" if short and short not in version else version

    flash_variants = [
        {
            "key": spec["key"],
            "label": spec["label"],
            "sizeMb": spec["sizeMb"],
            "ota": spec["ota"],
            "otaSlot": spec["otaSlot"],
            "storageMb": spec["storageMb"],
            "chipCount": len(entries),
            "prefix": spec["prefix"],
            "manifest": f"manifest-{spec['key']}.json",
            "index": f"index-{spec['key']}.json",
        }
        for spec, entries in variants
    ]

    default_key = "4mb" if any(spec["key"] == "4mb" for spec, _ in variants) else variants[0][0]["key"]
    summary_parts = []

    for spec, entries in variants:
        chips = [info for _, info in entries]
        for src_dir, info in entries:
            dest_dir = fw_out / spec["prefix"] / info["chip"] if spec["prefix"] else fw_out / info["chip"]
            shutil.copytree(src_dir, dest_dir)

        manifest = build_manifest(spec, chips, shown)
        index = build_index(spec, chips, version, commit, args.repo, flash_variants)

        manifest_text = json.dumps(manifest, ensure_ascii=False, indent=2) + "\n"
        # 设备端 OTA 检查更新时 index.json 上限为 16 KiB（fw_update.c INDEX_MAX），紧凑序列化以留足余量
        index_text = json.dumps(index, ensure_ascii=False, separators=(",", ":")) + "\n"
        if len(index_text.encode("utf-8")) > 16384:
            sys.exit(f"index-{spec['key']}.json 超过设备端 16 KiB 上限：{len(index_text.encode('utf-8'))} B")

        (fw_out / f"manifest-{spec['key']}.json").write_text(manifest_text, encoding="utf-8")
        (fw_out / f"index-{spec['key']}.json").write_text(index_text, encoding="utf-8")

        if spec["key"] == default_key:
            (fw_out / "manifest.json").write_text(manifest_text, encoding="utf-8")
            (fw_out / "index.json").write_text(index_text, encoding="utf-8")

        summary_parts.append(f"{spec['label']}({len(chips)} 芯片)")

    total = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"站点 → {out}（{', '.join(summary_parts)}；共 {total / 1024 / 1024:.1f} MB）")


if __name__ == "__main__":
    main()
