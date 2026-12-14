/*
 * 对照发布站点检查固件，并在用户确认后下载本芯片的 app 镜像做 OTA。
 * 站点地址是 Kconfig 的 OIH_APP_FW_INDEX_URL（缺省 https://flash-gateway.pages.dev/firmware/index.json）。
 */
#ifndef OIH_FW_UPDATE_H
#define OIH_FW_UPDATE_H

#include <stddef.h>

#include "esp_err.h"

/* 正在下载或写入时为 1。手动上传应避开这段时间。 */
int fw_update_busy(void);

/* 写出一行 JSON：current、latest、update、chip、size、error。
 * 查不到站点时 update 为 false、error 为简体中文说明，仍然返回 ESP_OK。 */
esp_err_t fw_update_query(char *out, size_t cap);

/* 重新拉取清单并下载写入。成功时 msg 为「升级成功，设备正在重启…」，返回 ESP_OK，调用方负责重启。
 * 已是最新、或已有一次升级在进行：ESP_ERR_INVALID_STATE。其它失败：ESP_FAIL 或 ESP_ERR_NO_MEM。
 * msg 都是简体中文，页面用 web_i18n.js 翻译。 */
esp_err_t fw_update_apply(char *msg, size_t cap);

#endif /* OIH_FW_UPDATE_H */
