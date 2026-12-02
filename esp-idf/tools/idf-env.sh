# 在当前 shell 里激活 ESP-IDF 环境（供 tools/ 下的脚本 source）。
#
#   IDF_PATH               ESP-IDF 的位置，缺省 ~/.espressif/esp-idf/v5.5.3
#   IDF_PYTHON_ENV_PATH    指定 Python 虚拟环境（可选）
#
# export.sh 按系统 python3 的版本号去找虚拟环境（~/.espressif/python_env/idf<版本>_py<X.Y>_env）。
# 系统 Python 升级之后对应的虚拟环境可能不存在；这时本脚本会改用已经装好的那个虚拟环境重试。

if ! command -v idf.py >/dev/null 2>&1; then
    # export.sh 不是为 `set -eu` 写的：激活期间暂时关掉，结束时恢复调用者的设置
    case $- in *e*) _oih_restore_e=1 ;; *) _oih_restore_e= ;; esac
    case $- in *u*) _oih_restore_u=1 ;; *) _oih_restore_u= ;; esac
    set +e +u
    : "${IDF_PATH:=$HOME/.espressif/esp-idf/v5.5.3}"
    export IDF_PATH
    if [ ! -f "$IDF_PATH/export.sh" ]; then
        echo "找不到 ESP-IDF：$IDF_PATH（请设置 IDF_PATH）" >&2
        return 1 2>/dev/null || exit 1
    fi
    . "$IDF_PATH/export.sh" >/dev/null 2>&1 || true
    if ! command -v idf.py >/dev/null 2>&1 && [ -z "${IDF_PYTHON_ENV_PATH:-}" ]; then
        # ESP-IDF 的主次版本号（虚拟环境目录名的一部分）
        _oih_idf_ver=$(sed -n 's/^set(IDF_VERSION_MAJOR \([0-9]*\)).*/\1/p' "$IDF_PATH/tools/cmake/version.cmake").$(sed -n 's/^set(IDF_VERSION_MINOR \([0-9]*\)).*/\1/p' "$IDF_PATH/tools/cmake/version.cmake")
        for _oih_env in $(find "$HOME/.espressif/python_env" -maxdepth 1 -name "idf${_oih_idf_ver}_py*_env" 2>/dev/null | sort -r); do
            export IDF_PYTHON_ENV_PATH="$_oih_env"
            . "$IDF_PATH/export.sh" >/dev/null 2>&1 || true
            if command -v idf.py >/dev/null 2>&1; then
                break
            fi
            unset IDF_PYTHON_ENV_PATH
        done
        unset _oih_idf_ver _oih_env
    fi
    if [ -n "$_oih_restore_e" ]; then set -e; fi
    if [ -n "$_oih_restore_u" ]; then set -u; fi
    unset _oih_restore_e _oih_restore_u
    if ! command -v idf.py >/dev/null 2>&1; then
        echo "ESP-IDF 环境激活失败：请手动执行 . \$IDF_PATH/export.sh 查看原因" >&2
        return 1 2>/dev/null || exit 1
    fi
fi
