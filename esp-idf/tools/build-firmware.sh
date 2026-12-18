#!/usr/bin/env bash
# 构建一个芯片的发布固件，并整理成网页刷机（web-flasher）要的目录。
#
#   esp-idf/tools/build-firmware.sh <芯片> [输出目录] [4mb|8mb|16mb]
#   esp-idf/tools/build-firmware.sh esp32c3 dist/firmware
#   esp-idf/tools/build-firmware.sh esp32s3 dist/firmware 8mb
#
# 芯片是 IDF_TARGET（esp32、esp32s2、esp32s3、esp32s31、esp32c3、esp32c6、esp32c61、esp32c5、esp32p4 …）。
# 输出目录缺省 dist/firmware，Flash 容量缺省 4mb（支持 4mb / 8mb / 16mb，也可由 OIH_FW_FLASH_SIZE 指定）。
# 相对路径按调用时的当前目录算。已有芯片用 ESP-IDF v5.5.x，esp32s31 用 v6.1.x：
# 已有 idf.py 就直接用，否则按 IDF_PATH 加载。
#
# 环境变量：
#   OIH_FW_BUILD_DIR   构建目录，缺省 esp-idf/build-<芯片>（非 4mb 时为 build-<芯片>-<flash>）
#   OIH_FW_FLASH_SIZE  Flash 容量（4mb / 8mb / 16mb），被第 3 个位置参数覆盖
#   OIH_FW_COMMIT      写进 info.json 的提交号，缺省取 git rev-parse HEAD
#   OIH_FW_VERSION     写进固件和 info.json 的版本号。缺省是提交的 UTC 日期加短提交号
#                      （20261214-abcdef0）。各芯片必须用同一串，否则站点拼不起来。
#                      最多 31 个字符（esp_app_desc.version 的上限）
#
# 产物：4mb 输出到 <输出目录>/<芯片>/（兼容旧版 OTA 与清单路径），
#       8mb / 16mb 输出到 <输出目录>/<flash>/<芯片>/：
#   bootloader.bin  partition-table.bin  ota_data_initial.bin   按 info.json 里的地址烧录
#   gateway-c-<芯片>[-<flash>]-app.bin        应用镜像：烧录用，也是管理页 /ota 升级时上传的文件
#   gateway-c-<芯片>[-<flash>]-factory.bin    从 0 地址起的整片镜像（esptool write_flash 0x0）。会覆盖 NVS
#   info.json                       芯片、Flash 容量、版本、各文件的烧录地址与 Flash 参数
set -euo pipefail

usage() {
  sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

case "${1:-}" in
  "" ) usage 2 ;;
  -h | --help) usage 0 ;;
esac
chip="$1"
out_root="${2:-dist/firmware}"
flash_raw="${3:-${OIH_FW_FLASH_SIZE:-4mb}}"
case "$(printf '%s' "$flash_raw" | tr '[:upper:]' '[:lower:]')" in
  4 | 4m | 4mb)   flash_key="4mb";  flash_label="4MB";  ota_slot_size=1966080 ;;
  8 | 8m | 8mb)   flash_key="8mb";  flash_label="8MB";  ota_slot_size=3997696 ;;
  16 | 16m | 16mb) flash_key="16mb"; flash_label="16MB"; ota_slot_size=8192000 ;;
  *)
    echo "不支持的 Flash 容量：$flash_raw（仅支持 4mb / 8mb / 16mb）" >&2
    exit 2
    ;;
esac
case "$out_root" in
  /*) ;;
  *) out_root="$PWD/$out_root" ;;
esac

proj="$(cd "$(dirname "$0")/.." && pwd)"
root="$(cd "$proj/.." && pwd)"
if [[ "$flash_key" == "4mb" ]]; then
  default_build="$proj/build-$chip"
  out="$out_root/$chip"
  file_suffix=""
else
  default_build="$proj/build-$chip-$flash_key"
  out="$out_root/$flash_key/$chip"
  file_suffix="-$flash_key"
fi
build="${OIH_FW_BUILD_DIR:-$default_build}"
case "$build" in
  /*) ;;
  *) build="$PWD/$build" ;;
esac

# shellcheck source=esp-idf/tools/idf-env.sh
. "$proj/tools/idf-env.sh"

# 与 README「构建」一节相同的叠加规则
defaults="sdkconfig.defaults"
if [[ -f "$proj/sdkconfig.defaults.$chip" ]]; then
  defaults="$defaults;sdkconfig.defaults.$chip"
fi
# 初代 esp32 的 DRAM 紧，不默认打开蓝牙。esp32s2 没有蓝牙控制器。
# esp32p4 的射频在协处理器上，这份发布构建只接 Wi-Fi，不附带蓝牙。
# 其余发布芯片在配网阶段用 NimBLE。
case "$chip" in
  esp32s3 | esp32s31 | esp32c3 | esp32c6 | esp32c61 | esp32c5) defaults="$defaults;sdkconfig.defaults.ble" ;;
esac
# 有外置 PSRAM 控制器的芯片才附上；C3 / C6 的 IDF 没有这块驱动。
case "$chip" in
  esp32 | esp32s2 | esp32s3 | esp32s31 | esp32c5 | esp32c61 | esp32p4) defaults="$defaults;sdkconfig.defaults.psram" ;;
esac
# Flash 容量与分区表覆盖放在最后，确保覆盖通用默认值
if [[ -f "$proj/sdkconfig.defaults.flash$flash_key" ]]; then
  defaults="$defaults;sdkconfig.defaults.flash$flash_key"
fi

commit="${OIH_FW_COMMIT:-$(git -C "$root" rev-parse HEAD 2>/dev/null || true)}"
if [[ -z "${OIH_FW_VERSION:-}" ]]; then
  # 日期取这次提交的 UTC 时间，不取构建时刻：同一提交的各芯片、以及重跑构建，版本都一样。
  OIH_FW_VERSION="$(python3 - "$root" "$commit" <<'PY'
import datetime, subprocess, sys
root, commit = sys.argv[1], sys.argv[2]
day = None
if commit and all(c in "0123456789abcdefABCDEF" for c in commit):
    try:
        ts = subprocess.check_output(
            ["git", "-C", root, "show", "-s", "--format=%ct", commit], text=True
        ).strip()
        day = datetime.datetime.fromtimestamp(int(ts), datetime.timezone.utc).strftime("%Y%m%d")
    except (OSError, subprocess.CalledProcessError, ValueError):
        day = None
if not day:
    day = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d")
short = commit[:7] if len(commit) >= 7 and all(c in "0123456789abcdefABCDEF" for c in commit[:7]) else ""
print(f"{day}-{short}" if short else day)
PY
)"
fi
if [[ ! "$OIH_FW_VERSION" =~ ^[0-9A-Za-z._+-]{1,31}$ ]]; then
  echo "发布版本号不合法：$OIH_FW_VERSION（最多 31 个字符，只能是数字、字母、. _ + -）" >&2
  exit 1
fi

echo "==> gateway-c-esp ${chip} (${flash_label}) ${OIH_FW_VERSION}（${defaults}）"
mkdir -p "$build"
# SDKCONFIG_DEFAULTS 只在生成 sdkconfig 时用一次：默认值改过就重新生成，否则一直按旧值构建
if [[ -f "$build/sdkconfig" ]]; then
  IFS=';' read -r -a defaults_files <<<"$defaults"
  for f in "${defaults_files[@]}"; do
    if [[ "$proj/$f" -nt "$build/sdkconfig" ]]; then
      echo "    $f 比 $build/sdkconfig 新，重新生成 sdkconfig"
      rm -f "$build/sdkconfig"
      break
    fi
  done
fi
(
  cd "$proj"
  idf.py -B "$build" \
    -D "IDF_TARGET=${chip}" \
    -D "SDKCONFIG=${build}/sdkconfig" \
    -D "SDKCONFIG_DEFAULTS=${defaults}" \
    -D "OIH_FW_VERSION=${OIH_FW_VERSION}" \
    build
)

for f in gateway-c-esp.bin bootloader/bootloader.bin partition_table/partition-table.bin \
  ota_data_initial.bin flasher_args.json flash_args; do
  [[ -f "$build/$f" ]] || {
    echo "$chip: 构建目录缺少 $f" >&2
    exit 1
  }
done

rm -rf "$out"
mkdir -p "$out"
cp "$build/bootloader/bootloader.bin" "$out/bootloader.bin"
cp "$build/partition_table/partition-table.bin" "$out/partition-table.bin"
cp "$build/ota_data_initial.bin" "$out/ota_data_initial.bin"
app_name="gateway-c-${chip}${file_suffix}-app.bin"
factory_name="gateway-c-${chip}${file_suffix}-factory.bin"
cp "$build/gateway-c-esp.bin" "$out/$app_name"

# 整片镜像：flash_args 里是 Flash 参数和「地址 文件」列表，相对构建目录
(
  cd "$build"
  python3 -m esptool --chip "$chip" merge_bin -o "$out/$factory_name" @flash_args
)

version="$OIH_FW_VERSION"
idf_version="$(idf.py --version 2>/dev/null | sed -n 's/^ESP-IDF //p' | head -n 1)"

python3 - "$build/flasher_args.json" "$out" "$chip" "$version" "$commit" "$idf_version" "$flash_label" "$flash_key" "$app_name" "$factory_name" "$ota_slot_size" <<'PY'
import json
import os
import sys
import time

args_path, out, chip, version, commit, idf_env, flash_label, flash_key, app_name, factory_name, ota_slot_size = sys.argv[1:12]
with open(args_path, encoding="utf-8") as f:
    args = json.load(f)

names = {
    "bootloader": "bootloader.bin",
    "partition-table": "partition-table.bin",
    "otadata": "ota_data_initial.bin",
    "app": app_name,
}
parts = []
for key, name in names.items():
    if key not in args:
        sys.exit(f"{chip}: flasher_args.json 里没有 {key}")
    parts.append({"name": key, "path": name, "offset": int(args[key]["offset"], 16),
                  "size": os.path.getsize(os.path.join(out, name))})
# 工程以后若多出要烧录的文件，这里不认识就停下，免得网页漏烧
known = {args[k]["file"] for k in names}
extra = sorted(set(args["flash_files"].values()) - known)
if extra:
    sys.exit(f"{chip}: flasher_args.json 里有本脚本没处理的文件：{extra}")
parts.sort(key=lambda p: p["offset"])

factory = factory_name
# esp-web-tools 的 chipFamily：ESP32、ESP32-S3、ESP32-C3 …
family = "ESP32" if chip == "esp32" else "ESP32-" + chip[len("esp32"):].upper()
info = {
    "chip": chip,
    "chipFamily": family,
    "flashSize": flash_label,
    "flashKey": flash_key,
    "otaSlotSize": int(ota_slot_size),
    "version": version,
    "commit": commit,
    "idf": idf_env,
    "built": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    "flash": args["flash_settings"],
    "parts": parts,
    "app": {"path": names["app"], "size": os.path.getsize(os.path.join(out, names["app"]))},
    "factory": {"path": factory, "size": os.path.getsize(os.path.join(out, factory))},
}
with open(os.path.join(out, "info.json"), "w", encoding="utf-8") as f:
    json.dump(info, f, ensure_ascii=False, indent=2)
    f.write("\n")
PY

echo "==> $chip ($flash_label) → $out"
ls -l "$out"
