#!/usr/bin/env bash
# 构建一个芯片的发布固件，并整理成网页刷机（web-flasher）要的目录。
#
#   esp-idf/tools/build-firmware.sh <芯片> [输出目录] [flash容量]
#   esp-idf/tools/build-firmware.sh --list-flashes <芯片>
#   esp-idf/tools/build-firmware.sh esp32c3 dist/firmware 4mb
#   esp-idf/tools/build-firmware.sh esp32s3 dist/firmware 32mb
#   esp-idf/tools/build-firmware.sh esp32p4 dist/firmware 128mb
#
# 各芯片实际支持的 Flash 容量列表（>= 4 MB；4 MB 采用单分区不支持网页 OTA，仅支持 USB / 网页串口线刷）：
#   esp32 / esp32s2 / esp32c3 / esp32c6 / esp32c61 : 4mb 8mb 16mb
#   esp32s3 / esp32c5                              : 4mb 8mb 16mb 32mb
#   esp32p4 / esp32s31                             : 4mb 8mb 16mb 32mb 64mb 128mb
#
# 环境变量：
#   OIH_FW_BUILD_DIR   构建目录，缺省 esp-idf/build-<芯片>（非 4mb 时为 build-<芯片>-<flash>）
#   OIH_FW_FLASH_SIZE  Flash 容量，被第 3 个位置参数覆盖（缺省 4mb）
#   OIH_FW_COMMIT      写进 info.json 的提交号，缺省取 git rev-parse HEAD
#   OIH_FW_VERSION     写进固件和 info.json 的版本号。缺省是提交的 UTC 日期加短提交号
#                      （20261214-abcdef0）。各芯片必须用同一串，否则站点拼不起来。
#                      最多 31 个字符（esp_app_desc.version 的上限）
#
# 产物：4mb 输出到 <输出目录>/<芯片>/，8mb 及以上输出到 <输出目录>/<flash>/<芯片>/：
#   bootloader.bin  partition-table.bin  [ota_data_initial.bin]   按 info.json 里的地址烧录
#   gateway-c-<芯片>[-<flash>]-app.bin        应用镜像（8MB 及以上同时供管理页 /ota 升级上传）
#   gateway-c-<芯片>[-<flash>]-factory.bin    从 0 地址起的整片镜像（esptool write_flash 0x0）。会覆盖 NVS
#   info.json                                 芯片、Flash 容量、OTA 支持、版本、各文件烧录地址与 Flash 参数
set -euo pipefail

usage() {
  sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

# 按 Espressif 官方硬件规格与 ESP-IDF 支持返回各芯片可构建的 Flash 容量列表（>= 4MB）
chip_supported_flashes() {
  case "$1" in
    esp32 | esp32s2 | esp32c3 | esp32c6 | esp32c61)
      echo "4mb 8mb 16mb"
      ;;
    esp32s3 | esp32c5)
      echo "4mb 8mb 16mb 32mb"
      ;;
    esp32p4 | esp32s31)
      echo "4mb 8mb 16mb 32mb 64mb 128mb"
      ;;
    *)
      echo "4mb 8mb 16mb"
      ;;
  esac
}

case "${1:-}" in
  "") usage 2 ;;
  -h | --help) usage 0 ;;
  --list-flashes)
    [[ -n "${2:-}" ]] || usage 2
    chip_supported_flashes "$2"
    exit 0
    ;;
esac

chip="$1"
out_root="${2:-dist/firmware}"
flash_raw="${3:-${OIH_FW_FLASH_SIZE:-4mb}}"
# 按芯片是否支持外置 PSRAM 决定 4 MB Flash 的分区布局：
#   - 不支持外置 PSRAM 的芯片（esp32c3 / esp32c6）：编译期裁剪非必要内置服务，4 MB 仍用双 OTA 分区（2×1.94 MB）
#   - 支持外置 PSRAM 的芯片：4 MB 保留全量内置服务，采用单分区（3.88 MB，仅支持线刷）；8 MB 及以上为双 OTA
chip_supports_psram() {
  case "$1" in
    esp32 | esp32s2 | esp32s3 | esp32s31 | esp32c5 | esp32c61 | esp32p4) return 0 ;;
    *) return 1 ;;
  esac
}

case "$(printf '%s' "$flash_raw" | tr '[:upper:]' '[:lower:]')" in
  4 | 4m | 4mb)
    flash_key="4mb"; flash_label="4MB"; storage_mb=0
    if chip_supports_psram "$chip"; then
      flash_defaults="sdkconfig.defaults.flash4mb"; app_slot_size=4063232; ota_enabled="false"
    else
      flash_defaults="sdkconfig.defaults.flash4mb_ota"; app_slot_size=2031616; ota_enabled="true"
    fi
    ;;
  8 | 8m | 8mb)       flash_key="8mb";   flash_label="8MB";   flash_defaults="sdkconfig.defaults.flash8mb";   app_slot_size=3997696; ota_enabled="true";  storage_mb=0 ;;
  16 | 16m | 16mb)    flash_key="16mb";  flash_label="16MB";  flash_defaults="sdkconfig.defaults.flash16mb";  app_slot_size=8192000; ota_enabled="true";  storage_mb=0 ;;
  32 | 32m | 32mb)    flash_key="32mb";  flash_label="32MB";  flash_defaults="sdkconfig.defaults.flash32mb";  app_slot_size=8192000; ota_enabled="true";  storage_mb=16 ;;
  64 | 64m | 64mb)    flash_key="64mb";  flash_label="64MB";  flash_defaults="sdkconfig.defaults.flash64mb";  app_slot_size=8192000; ota_enabled="true";  storage_mb=48 ;;
  128 | 128m | 128mb) flash_key="128mb"; flash_label="128MB"; flash_defaults="sdkconfig.defaults.flash128mb"; app_slot_size=8192000; ota_enabled="true";  storage_mb=112 ;;
  *)
    echo "不支持的 Flash 容量：$flash_raw（支持 4mb / 8mb / 16mb / 32mb / 64mb / 128mb）" >&2
    exit 2
    ;;
esac

supported_flashes="$(chip_supported_flashes "$chip")"
flash_ok=0
for sf in $supported_flashes; do
  if [[ "$sf" == "$flash_key" ]]; then
    flash_ok=1
    break
  fi
done
if [[ "$flash_ok" -ne 1 ]]; then
  echo "$chip 不支持 ${flash_label} Flash（该芯片支持：${supported_flashes}）" >&2
  exit 2
fi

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
# Flash 容量、分区表与 OTA 开关覆盖放在最后，确保覆盖通用默认值
if [[ -f "$proj/$flash_defaults" ]]; then
  defaults="$defaults;$flash_defaults"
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

echo "==> gateway-c-esp ${chip} (${flash_label}, OTA=${ota_enabled}) ${OIH_FW_VERSION}（${defaults}）"
mkdir -p "$build"
# SDKCONFIG_DEFAULTS 只在生成 sdkconfig 时用一次：默认值或分区表改过就重新生成，否则一直按旧值构建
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
  flasher_args.json flash_args; do
  [[ -f "$build/$f" ]] || {
    echo "$chip: 构建目录缺少 $f" >&2
    exit 1
  }
done

rm -rf "$out"
mkdir -p "$out"
cp "$build/bootloader/bootloader.bin" "$out/bootloader.bin"
cp "$build/partition_table/partition-table.bin" "$out/partition-table.bin"
if [[ -f "$build/ota_data_initial.bin" ]]; then
  cp "$build/ota_data_initial.bin" "$out/ota_data_initial.bin"
fi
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

python3 - "$build/flasher_args.json" "$out" "$chip" "$version" "$commit" "$idf_version" \
  "$flash_label" "$flash_key" "$app_name" "$factory_name" "$app_slot_size" "$ota_enabled" "$storage_mb" "$supported_flashes" <<'PY'
import json
import os
import sys
import time

(
    args_path, out, chip, version, commit, idf_env,
    flash_label, flash_key, app_name, factory_name,
    app_slot_size, ota_enabled, storage_mb, supported_flashes,
) = sys.argv[1:15]
with open(args_path, encoding="utf-8") as f:
    args = json.load(f)

ota_bool = ota_enabled == "true"
required_names = {
    "bootloader": "bootloader.bin",
    "partition-table": "partition-table.bin",
    "app": app_name,
}
optional_names = {
    "otadata": "ota_data_initial.bin",
}
parts = []
known = set()
for key, name in required_names.items():
    if key not in args:
        sys.exit(f"{chip}: flasher_args.json 里没有 {key}")
    parts.append({"name": key, "path": name, "offset": int(args[key]["offset"], 16),
                  "size": os.path.getsize(os.path.join(out, name))})
    known.add(args[key]["file"])
for key, name in optional_names.items():
    if key in args:
        file_path = os.path.join(out, name)
        if not os.path.isfile(file_path):
            sys.exit(f"{chip}: flasher_args.json 有 {key} 但缺少 {name}")
        parts.append({"name": key, "path": name, "offset": int(args[key]["offset"], 16),
                      "size": os.path.getsize(file_path)})
        known.add(args[key]["file"])
# 工程以后若多出要烧录的文件，这里不认识就停下，免得网页漏烧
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
    "ota": ota_bool,
    "appSlotSize": int(app_slot_size),
    "storageMb": int(storage_mb),
    "supportedFlashes": supported_flashes.split(),
    "version": version,
    "commit": commit,
    "idf": idf_env,
    "built": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    "flash": args["flash_settings"],
    "parts": parts,
    "app": {"path": app_name, "size": os.path.getsize(os.path.join(out, app_name))},
    "factory": {"path": factory, "size": os.path.getsize(os.path.join(out, factory))},
}
with open(os.path.join(out, "info.json"), "w", encoding="utf-8") as f:
    json.dump(info, f, ensure_ascii=False, indent=2)
    f.write("\n")
PY

echo "==> $chip ($flash_label, OTA=${ota_enabled}) → $out"
ls -l "$out"
