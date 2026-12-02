#ifndef OIH_APP_FACTORY_RESET_H
#define OIH_APP_FACTORY_RESET_H

/* 监视 BOOT 键（CONFIG_OIH_APP_RESET_GPIO，-1 时为空操作）：
 * 按住 2 秒后松开进入配网（不删除已保存的 Wi-Fi 和 token）；
 * 按住 5 秒清除全部配置并重启。 */
void factory_reset_button_start(void);

#endif /* OIH_APP_FACTORY_RESET_H */
