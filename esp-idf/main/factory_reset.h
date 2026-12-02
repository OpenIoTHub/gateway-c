#ifndef OIH_APP_FACTORY_RESET_H
#define OIH_APP_FACTORY_RESET_H

/* 监视恢复出厂按键（CONFIG_OIH_APP_RESET_GPIO，缺省为开发板的 BOOT 键）：
 * 按住 5 秒清除全部配置并重启。GPIO 配置为 -1 时为空操作。 */
void factory_reset_button_start(void);

#endif /* OIH_APP_FACTORY_RESET_H */
