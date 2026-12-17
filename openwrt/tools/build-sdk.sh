#!/usr/bin/env bash
# Build gateway-c (and optionally luci-app-gateway-c + i18n packs) inside an
# official OpenWrt SDK container (ghcr.io/openwrt/sdk:<arch>-<release>).
#
# Expected mounts:
#   /src   Clean gateway-c source tree (CMakeLists.txt at /src/CMakeLists.txt)
#   /out   Writable directory receiving normalized .ipk / .apk files
#
# Required environment variables:
#   OPENWRT_SERIES      OpenWrt branch series, e.g. 21.02 / 22.03 / 23.05 / 24.10 / 25.12
#   OPENWRT_ARCH        OpenWrt package architecture, e.g. x86_64 / aarch64_cortex-a53
#
# Optional environment variables:
#   BUILD_LUCI              1 to also build arch-independent luci-app-gateway-c + i18n (default: 0)
#   OIH_PKG_VERSION         Override PKG_VERSION (default: read from openwrt/gateway-c/Makefile)
#   OIH_PKG_RELEASE         Override PKG_RELEASE (default: read from openwrt/gateway-c/Makefile)
#   OIH_PKG_SOURCE_VERSION  Git commit SHA written into `gateway-c --version`
set -euo pipefail

: "${OPENWRT_SERIES:?OPENWRT_SERIES is required}"
: "${OPENWRT_ARCH:?OPENWRT_ARCH is required}"

BUILD_LUCI="${BUILD_LUCI:-0}"
SRC_DIR="${SRC_DIR:-/src}"
OUT_DIR="${OUT_DIR:-/out}"

# Never let PKG_* variables leak from the environment into OpenWrt's sub-makes
# (e.g. luci-base / csstidy / toolchain), which would corrupt their PKG_VERSION.
oih_pkg_version="${OIH_PKG_VERSION:-${PKG_VERSION:-}}"
oih_pkg_release="${OIH_PKG_RELEASE:-${PKG_RELEASE:-}}"
oih_pkg_source_version="${OIH_PKG_SOURCE_VERSION:-${PKG_SOURCE_VERSION:-}}"
unset PKG_VERSION PKG_RELEASE PKG_SOURCE_VERSION

cd /builder

# Snapshot SDK containers do not bundle the unpacked SDK archive; setup.sh fetches it.
if [[ ! -d ./scripts && -x ./setup.sh ]]; then
  ./setup.sh
fi

# Copy both the OpenWrt feed and the gateway-c source tree into writable locations
# inside the container: OpenWrt's USE_SOURCE_DIR symlinks PKG_BUILD_DIR to the source
# directory and writes `.source_dir` / build artifacts inside it, so `/src` mounted
# read-only cannot be used directly. Putting USE_SOURCE_DIR inside gateway-c's own
# Makefile also keeps it isolated from upstream dependencies (openssl, libssh2, etc.).
WORK_SRC="/builder/oih-src"
FEED_DIR="/builder/oih-feed"
rm -rf "$WORK_SRC" "$FEED_DIR"
cp -a "$SRC_DIR" "$WORK_SRC"
cp -a "$SRC_DIR/openwrt" "$FEED_DIR"

if [[ -z "$oih_pkg_version" ]]; then
  oih_pkg_version="$(sed -n 's/^PKG_VERSION:=//p' "$FEED_DIR/gateway-c/Makefile" | head -n1)"
fi
if [[ -z "$oih_pkg_release" ]]; then
  oih_pkg_release="$(sed -n 's/^PKG_RELEASE:=//p' "$FEED_DIR/gateway-c/Makefile" | head -n1)"
fi
if [[ -z "$oih_pkg_source_version" ]]; then
  oih_pkg_source_version="$(sed -n 's/^PKG_SOURCE_VERSION:=//p' "$FEED_DIR/gateway-c/Makefile" | head -n1)"
fi

echo "=== OpenWrt ${OPENWRT_SERIES} / ${OPENWRT_ARCH} | gateway-c ${oih_pkg_version}-${oih_pkg_release} (${oih_pkg_source_version:0:7}) | luci=${BUILD_LUCI} ==="

# Point gateway-c directly at WORK_SRC (local source, no git clone) and set versions cleanly.
sed -i \
  -e "s|^PKG_VERSION:=.*|PKG_VERSION:=${oih_pkg_version}|" \
  -e "s|^PKG_RELEASE:=.*|PKG_RELEASE:=${oih_pkg_release}|" \
  -e "s|^PKG_SOURCE_VERSION:=.*|PKG_SOURCE_VERSION:=${oih_pkg_source_version}|" \
  "$FEED_DIR/gateway-c/Makefile"

# Inject USE_SOURCE_DIR right after `include $(TOPDIR)/rules.mk` so it applies ONLY
# to gateway-c and never leaks into openssl / libssh2 sub-makes.
sed -i "1a\\
USE_SOURCE_DIR:=${WORK_SRC}
" "$FEED_DIR/gateway-c/Makefile"

sed -i \
  -e "s|^PKG_VERSION:=.*|PKG_VERSION:=${oih_pkg_version}|" \
  -e "s|^PKG_RELEASE:=.*|PKG_RELEASE:=${oih_pkg_release}|" \
  "$FEED_DIR/luci-app-gateway-c/Makefile"

# Build a minimal feeds.conf:
# - Mirror git.openwrt.org URLs to github.com/openwrt for speed & reliability on GitHub Actions.
# - Sparse-fetch `base` (package/ only, skipping target/linux/*) and `packages` (libs/libssh2/ only)
#   at the exact pinned refs from feeds.conf.default so `feeds update` finishes in seconds instead
#   of indexing 2,500+ unrelated packages.
# - Include `luci` (only luci.mk + modules/luci-base/ + libs/ + build/) when BUILD_LUCI=1.
rewrite_url() {
  echo "$1" | sed \
    -e 's|^https://git\.openwrt\.org/feed/|https://github.com/openwrt/|' \
    -e 's|^https://git\.openwrt\.org/openwrt/|https://github.com/openwrt/|' \
    -e 's|^https://git\.openwrt\.org/project/|https://github.com/openwrt/|' \
    -e 's|^git://git\.openwrt\.org/feed/|https://github.com/openwrt/|' \
    -e 's|^git://git\.openwrt\.org/openwrt/|https://github.com/openwrt/|' \
    -e 's|^git://git\.openwrt\.org/project/|https://github.com/openwrt/|'
}

sparse_fetch_feed() {
  local name="$1" spec="$2" dest="$3"
  shift 3
  local url ref
  if [[ "$spec" == *"^"* ]]; then
    url="${spec%%^*}"
    ref="${spec#*^}"
  elif [[ "$spec" == *";"* ]]; then
    url="${spec%%;*}"
    ref="${spec#*;}"
  else
    url="$spec"
    ref="HEAD"
  fi
  url="$(rewrite_url "$url")"
  echo "Sparse-fetching feed '${name}' from ${url} @ ${ref} ..."
  rm -rf "$dest"
  git init -q "$dest"
  git -C "$dest" remote add origin "$url"
  git -C "$dest" config core.sparseCheckout true
  printf '%s\n' "$@" > "$dest/.git/info/sparse-checkout"
  local ok=0
  for attempt in 1 2 3; do
    if git -C "$dest" fetch --depth 1 origin "$ref"; then
      ok=1
      break
    fi
    if git -C "$dest" fetch origin "$ref"; then
      ok=1
      break
    fi
    echo "Fetch of feed '${name}' failed (attempt ${attempt}), retrying in 10s..." >&2
    sleep 10
  done
  if [[ "$ok" -ne 1 ]]; then
    echo "ERROR: failed to fetch feed '${name}' from ${url} @ ${ref}" >&2
    exit 1
  fi
  git -C "$dest" checkout -q FETCH_HEAD
}

feed_spec() {
  awk -v target="$1" '
    /^[[:space:]]*#/ || /^[[:space:]]*$/ { next }
    {
      i = 2
      while (i <= NF && $i ~ /^--/) i++
      if (i < NF && $i == target) {
        print $(i + 1)
        exit
      }
    }
  ' feeds.conf.default
}

BASE_SPEC="$(feed_spec base)"
PKG_SPEC="$(feed_spec packages)"
: "${BASE_SPEC:?failed to parse base feed from feeds.conf.default}"
: "${PKG_SPEC:?failed to parse packages feed from feeds.conf.default}"

: > feeds.conf
sparse_fetch_feed base "$BASE_SPEC" /builder/min-base "package/"
echo "src-link base /builder/min-base" >> feeds.conf
if [[ "$BUILD_LUCI" == "1" ]]; then
  sparse_fetch_feed packages "$PKG_SPEC" /builder/min-packages "libs/libssh2/" "net/cgi-io/"
else
  sparse_fetch_feed packages "$PKG_SPEC" /builder/min-packages "libs/libssh2/"
fi
echo "src-link packages /builder/min-packages" >> feeds.conf

if [[ "$BUILD_LUCI" == "1" ]]; then
  LUCI_SPEC="$(feed_spec luci)"
  : "${LUCI_SPEC:?failed to parse luci feed from feeds.conf.default}"
  sparse_fetch_feed luci "$LUCI_SPEC" /builder/min-luci "/luci.mk" "/LICENSE" "/NOTICE" "modules/luci-base/" "libs/" "build/" "contrib/package/"
  echo "src-link luci /builder/min-luci" >> feeds.conf
fi

echo "src-link oih ${FEED_DIR}" >> feeds.conf

echo "--- feeds.conf ---"
cat feeds.conf

./scripts/feeds update -a
./scripts/feeds install -p oih gateway-c
if [[ "$BUILD_LUCI" == "1" ]]; then
  ./scripts/feeds install -p oih luci-app-gateway-c
fi

cat > .config <<EOF
CONFIG_ALL=n
CONFIG_ALL_KMODS=n
CONFIG_ALL_NONSHARED=n
CONFIG_SIGNED_PACKAGES=n
CONFIG_PACKAGE_gateway-c=m
CONFIG_GATEWAY_C_SSH=y
EOF

if [[ "$BUILD_LUCI" == "1" ]]; then
  cat >> .config <<EOF
CONFIG_PACKAGE_luci-app-gateway-c=m
CONFIG_LUCI_LANG_zh_Hans=y
CONFIG_LUCI_LANG_zh_Hant=y
CONFIG_LUCI_LANG_ja=y
CONFIG_LUCI_LANG_ko=y
EOF
fi

make defconfig

echo "--- Selected gateway-c config ---"
grep -E 'GATEWAY_C|gateway-c' .config || true

jobs="$(nproc 2>/dev/null || echo 2)"

# Compile gateway-c (automatically builds libopenssl, zlib, libssh2 dependencies).
make package/gateway-c/compile -j"$jobs" V=s || make package/gateway-c/compile -j1 V=s

if [[ "$BUILD_LUCI" == "1" ]]; then
  # Retry with -j1 if an upstream dependency (e.g. lua) hits a parallel jobserver glitch.
  make package/luci-app-gateway-c/compile -j"$jobs" V=s || make package/luci-app-gateway-c/compile -j1 V=s
fi

mkdir -p "$OUT_DIR"

# Collect and normalize filenames so every (OpenWrt series, arch) artifact is
# uniquely named for flat GitHub Releases uploads.
#
# OpenWrt opkg output:
#   gateway-c_0.1.0-1_x86_64.ipk        -> gateway-c_0.1.0-1_openwrt-23.05_x86_64.ipk
#   gateway-c_0.1.0-r1_x86_64.ipk       -> gateway-c_0.1.0-r1_openwrt-24.10_x86_64.ipk
#   luci-app-gateway-c_0.1.0-r1_all.ipk -> luci-app-gateway-c_0.1.0-r1_openwrt-24.10_all.ipk
#
# OpenWrt 25.12 apk output (arch is NOT in the original filename):
#   gateway-c-0.1.0-r1.apk              -> gateway-c_0.1.0-r1_openwrt-25.12_x86_64.apk
#   luci-app-gateway-c-0.1.0-r1.apk     -> luci-app-gateway-c_0.1.0-r1_openwrt-25.12_all.apk
found=0
while IFS= read -r -d '' pkg; do
  base="$(basename "$pkg")"
  ext="${base##*.}"
  stem="${base%.*}"

  if [[ "$ext" == "ipk" ]]; then
    # Format: <name>_<ver>_<arch>.ipk
    name="${stem%%_*}"
    rest="${stem#*_}"
    ver="${rest%%_*}"
    arch="${rest#*_}"
    out_name="${name}_${ver}_openwrt-${OPENWRT_SERIES}_${arch}.ipk"
  elif [[ "$ext" == "apk" ]]; then
    # Format: <name>-<ver>.apk where <name> is one of our packages
    case "$stem" in
      gateway-c-*)
        name="gateway-c"
        ver="${stem#gateway-c-}"
        arch="$OPENWRT_ARCH"
        ;;
      luci-app-gateway-c-*)
        name="luci-app-gateway-c"
        ver="${stem#luci-app-gateway-c-}"
        arch="all"
        ;;
      luci-i18n-gateway-c-*)
        # e.g. luci-i18n-gateway-c-zh-cn-0.1.0-r1
        # Split before the first -<digit> segment
        name="$(echo "$stem" | sed -E 's/-[0-9].*$//')"
        ver="${stem#"${name}-"}"
        arch="all"
        ;;
      *)
        echo "Skipping unexpected apk: $base" >&2
        continue
        ;;
    esac
    out_name="${name}_${ver}_openwrt-${OPENWRT_SERIES}_${arch}.apk"
  else
    continue
  fi

  cp -f "$pkg" "$OUT_DIR/$out_name"
  if [[ "$ext" == "ipk" ]]; then
    ctrl="$(
      (tar -zxf "$OUT_DIR/$out_name" -O ./control.tar.gz 2>/dev/null || tar -zxf "$OUT_DIR/$out_name" -O control.tar.gz) \
      | (tar -zxf - -O ./control 2>/dev/null || true)
    )"
    if [[ -z "$ctrl" ]]; then
      ctrl="$(
        (tar -zxf "$OUT_DIR/$out_name" -O ./control.tar.gz 2>/dev/null || tar -zxf "$OUT_DIR/$out_name" -O control.tar.gz) \
        | tar -zxf - -O control
      )"
    fi
    if ! grep -q '^Package:' <<<"$ctrl" || ! grep -q '^Version:' <<<"$ctrl" || ! grep -q '^Architecture:' <<<"$ctrl"; then
      echo "ERROR: invalid ipk control metadata in ${out_name}" >&2
      exit 1
    fi
    meta="$(grep -E '^(Package|Version|Architecture|Depends):' <<<"$ctrl" | tr '\n' ' ')"
    echo "Packaged: $base -> $out_name ($(wc -c < "$OUT_DIR/$out_name" | tr -d ' ') bytes) | $meta"
  else
    if [[ ! -s "$OUT_DIR/$out_name" ]]; then
      echo "ERROR: empty apk package ${out_name}" >&2
      exit 1
    fi
    echo "Packaged: $base -> $out_name ($(wc -c < "$OUT_DIR/$out_name" | tr -d ' ') bytes)"
  fi
  found=$((found + 1))
done < <(find bin/packages -path '*/oih/*' \( -name 'gateway-c*.ipk' -o -name 'gateway-c*.apk' -o -name 'luci-*gateway-c*.ipk' -o -name 'luci-*gateway-c*.apk' \) -print0)

if [[ "$found" -eq 0 ]]; then
  echo "ERROR: no gateway-c packages produced under bin/packages" >&2
  find bin/packages -maxdepth 4 -ls || true
  exit 1
fi

expected_min=1
if [[ "$BUILD_LUCI" == "1" ]]; then
  expected_min=6
fi
if [[ "$found" -lt "$expected_min" ]]; then
  echo "ERROR: expected at least ${expected_min} packages, found ${found}" >&2
  ls -la "$OUT_DIR"
  exit 1
fi

echo "=== Built ${found} package(s) in ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
