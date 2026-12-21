/*
 * 对照发布站点检查固件，并在用户确认后下载本芯片的 app 镜像做 OTA。
 * 站点地址是 Kconfig 的 OIH_APP_FW_INDEX_URL（缺省 https://flash-gateway.pages.dev/firmware/index.json）。
 */
#ifndef OIH_FW_UPDATE_H
#define OIH_FW_UPDATE_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* 正在下载或写入时为 1。手动上传应避开这段时间。 */
int fw_update_busy(void);

/* 本固件的 Flash 规格标识（"4mb" / "8mb" / "16mb" / "32mb" / "64mb" / "128mb"，未启用 OTA 时返回 ""）。 */
const char *fw_update_flash_key(void);

/* 写出本固件实际对照的发布清单 URL（4MB 为 index.json，其余为 index-<flash>.json）。成功返回 0。 */
int fw_update_index_url(char *out, size_t cap);

/* 写出当前升级进度的一行 JSON：busy，以及进行中的 phase / pct / msg。
 * 没有进行中的任务（含已经结束或失败）时 busy 为 false。 */
esp_err_t fw_update_progress(char *out, size_t cap);

/* 写出一行 JSON：current、latest、update、chip、size、error。
 * 查不到站点时 update 为 false、error 为简体中文说明，仍然返回 ESP_OK。
 * 不阻塞：联网检查在后台任务里做，这里只给上一次的结果（还没有就是空结果）。
 * 后台检查还在进行时多一个 "checking":true，调用方过几秒再问。 */
esp_err_t fw_update_query(char *out, size_t cap);

/* 开始一次升级（后台任务）。ESP_OK 后用 fw_update_next 逐行取进度，最后 fw_update_join。
 * 已在升级、正在后台检查更新（ESP_ERR_INVALID_STATE）或内存不足时不启动任务，msg 是简体中文原因。 */
esp_err_t fw_update_begin(char *msg, size_t cap);

/* 取下一行 UTF-8 文本（一行一个 JSON，自带换行）。*final_out 为 1 时这是最后一行。
 * phase 为 check / download / downloaded / write / done / error。wait_ms 内没有新行返回 ESP_ERR_TIMEOUT。 */
esp_err_t fw_update_next(char *line, size_t cap, uint32_t wait_ms, int *final_out, esp_err_t *err_out);

/* 等后台任务停住并回收它。返回这次升级的结果；失败时清除“正在升级”。 */
esp_err_t fw_update_join(void);

#endif /* OIH_FW_UPDATE_H */
