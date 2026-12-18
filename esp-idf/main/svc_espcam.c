#include "svc_espcam.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "app_config.h"
#include "app_gateway.h"
#include "net.h"
#include "oih/oih_config.h"
#include "oih/oih_pal.h"
#include "svc_espcam_cfg.h"
#include "svc_guard_esp.h"
#include "svc_nas.h"
#include "svc_zbthread.h"

#define ESPCAM_INSTANCE "gateway-c-espcam"
#define ESPCAM_SERVICE  "_iotdevice._tcp"

#if CONFIG_OIH_APP_ESPCAM

static const char *TAG = "espcam";

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_camera.h"
#include "esp_http_server.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ESPCAM_LED_TIMER   LEDC_TIMER_1
#define ESPCAM_LED_CHANNEL LEDC_CHANNEL_1
#define ESPCAM_LED_MODE    LEDC_LOW_SPEED_MODE

static oih_mutex_t *s_mx;      /* 保护状态、启停、配置读写 */
static oih_mutex_t *s_cam_mx;  /* 串行化摄像头采集与 sensor 寄存器访问 */
static espcam_cfg_t s_cfg;
static bool s_inited;
static bool s_running;
static bool s_cam_ready;
static bool s_led_ready;
static volatile bool s_stop_stream;
static int s_led_intensity;
static httpd_handle_t s_httpd;
static char s_sensor_name[32];
static char s_error[192];

static void set_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static const char *sensor_name_from_pid(int pid)
{
    switch (pid) {
    case OV2640_PID: return "OV2640";
    case OV3660_PID: return "OV3660";
    case OV5640_PID: return "OV5640";
    case OV7670_PID: return "OV7670";
    case OV7725_PID: return "OV7725";
    case OV9650_PID: return "OV9650";
    case NT99141_PID: return "NT99141";
    case GC2145_PID: return "GC2145";
    case GC032A_PID: return "GC032A";
    case GC0308_PID: return "GC0308";
    case BF3005_PID: return "BF3005";
    case BF20A6_PID: return "BF20A6";
    case SC030IOT_PID: return "SC030IOT";
    case SC031GS_PID: return "SC031GS";
    case SC101IOT_PID: return "SC101IOT";
    default: return "Unknown";
    }
}

static bool has_psram(void)
{
#if CONFIG_SPIRAM
    return esp_psram_is_initialized();
#else
    return false;
#endif
}

/* ---------------- LED 补光灯 ---------------- */

static void led_stop(void)
{
    if (!s_led_ready) {
        return;
    }
    ledc_stop(ESPCAM_LED_MODE, ESPCAM_LED_CHANNEL, 0);
    s_led_ready = false;
    s_led_intensity = 0;
}

static void led_init(int gpio_num)
{
    ledc_timer_config_t timer_cfg;
    ledc_channel_config_t ch_cfg;

    led_stop();
    if (gpio_num < 0 || gpio_num > OIH_ESPCAM_MAX_GPIO) {
        return;
    }
    memset(&timer_cfg, 0, sizeof(timer_cfg));
    timer_cfg.speed_mode = ESPCAM_LED_MODE;
    timer_cfg.duty_resolution = LEDC_TIMER_8_BIT;
    timer_cfg.timer_num = ESPCAM_LED_TIMER;
    timer_cfg.freq_hz = 1000;
    timer_cfg.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&timer_cfg) != ESP_OK) {
        return;
    }
    memset(&ch_cfg, 0, sizeof(ch_cfg));
    ch_cfg.gpio_num = gpio_num;
    ch_cfg.speed_mode = ESPCAM_LED_MODE;
    ch_cfg.channel = ESPCAM_LED_CHANNEL;
    ch_cfg.timer_sel = ESPCAM_LED_TIMER;
    ch_cfg.duty = 0;
    ch_cfg.hpoint = 0;
    if (ledc_channel_config(&ch_cfg) != ESP_OK) {
        return;
    }
    s_led_ready = true;
    s_led_intensity = 0;
}

static void led_set_intensity(int val)
{
    if (!s_led_ready) {
        return;
    }
    if (val < 0) {
        val = 0;
    }
    if (val > 255) {
        val = 255;
    }
    s_led_intensity = val;
    ledc_set_duty(ESPCAM_LED_MODE, ESPCAM_LED_CHANNEL, (uint32_t)val);
    ledc_update_duty(ESPCAM_LED_MODE, ESPCAM_LED_CHANNEL);
}

/* ---------------- mDNS 注册与注销 ---------------- */

static void register_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    char name_txt[64], id_txt[72], ver_txt[48], hostname[40], ip[16];
    const char *text[5];
    const char *ipv4[1];
    oih_service_entry_t e;

    if (!gw || !s_running) {
        return;
    }
    snprintf(name_txt, sizeof(name_txt), "name=%s", s_cfg.name[0] ? s_cfg.name : "ESP32 Camera");
    snprintf(id_txt, sizeof(id_txt), "id=espcam@%s", app_config_uuid());
    snprintf(ver_txt, sizeof(ver_txt), "version=%s", OIH_GATEWAY_VERSION);
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s.local.", app_config_uuid());
    net_ip_str(ip, sizeof(ip));
    ipv4[0] = ip;

    text[0] = name_txt;
    text[1] = "model=" OIH_ESPCAM_MODEL;
    text[2] = id_txt;
    text[3] = "target=" CONFIG_IDF_TARGET;
    text[4] = ver_txt;

    memset(&e, 0, sizeof(e));
    e.instance = ESPCAM_INSTANCE;
    e.service = ESPCAM_SERVICE;
    e.domain = "local";
    e.hostname = hostname;
    e.port = s_cfg.port;
    e.text = text;
    e.n_text = 5;
    e.ttl = 120;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = ip[0] ? 1 : 0;
    oih_gateway_register_service(gw, &e);
}

static void unregister_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    if (gw) {
        oih_gateway_unregister_service(gw, ESPCAM_INSTANCE, ESPCAM_SERVICE, "local");
    }
}

/* ---------------- 摄像头 HTTP 服务 ---------------- */

static esp_err_t cam_index_get(httpd_req_t *req)
{
    static const char html[] =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESPCAM</title>"
        "<style>body{margin:0;background:#111;color:#eee;font-family:sans-serif;text-align:center}"
        "img{max-width:100vw;max-height:85vh;display:block;margin:12px auto;background:#000}"
        "a{color:#4ade80;margin:0 10px}</style></head><body>"
        "<img src='/stream' alt='ESPCAM'>"
        "<p><a href='/capture' target='_blank'>Snapshot</a>"
        "<a href='/status' target='_blank'>Status JSON</a></p>"
        "</body></html>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t cam_capture_get(httpd_req_t *req)
{
    camera_fb_t *fb = NULL;
    uint8_t *jpg_buf = NULL;
    size_t jpg_len = 0;
    esp_err_t rc;

    oih_mutex_lock(s_cam_mx);
    if (!s_cam_ready) {
        oih_mutex_unlock(s_cam_mx);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_send(req, "camera not ready", HTTPD_RESP_USE_STRLEN);
    }
    fb = esp_camera_fb_get();
    if (!fb) {
        oih_mutex_unlock(s_cam_mx);
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_send(req, "capture failed", HTTPD_RESP_USE_STRLEN);
    }
    if (fb->format == PIXFORMAT_JPEG) {
        jpg_buf = fb->buf;
        jpg_len = fb->len;
    } else if (!frame2jpg(fb, 80, &jpg_buf, &jpg_len)) {
        esp_camera_fb_return(fb);
        oih_mutex_unlock(s_cam_mx);
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_send(req, "jpeg encode failed", HTTPD_RESP_USE_STRLEN);
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    rc = httpd_resp_send(req, (const char *)jpg_buf, (ssize_t)jpg_len);
    if (fb->format != PIXFORMAT_JPEG && jpg_buf) {
        free(jpg_buf);
    }
    esp_camera_fb_return(fb);
    oih_mutex_unlock(s_cam_mx);
    return rc;
}

static esp_err_t cam_stream_get(httpd_req_t *req)
{
    static const char *STREAM_CT = "multipart/x-mixed-replace;boundary=frame";
    static const char *PART_HDR = "\r\n--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";
    char hdr[96];
    esp_err_t rc = ESP_OK;

    httpd_resp_set_type(req, STREAM_CT);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    while (!s_stop_stream && rc == ESP_OK) {
        camera_fb_t *fb = NULL;
        uint8_t *jpg_buf = NULL;
        size_t jpg_len = 0;
        int hlen;

        oih_mutex_lock(s_cam_mx);
        if (!s_cam_ready) {
            oih_mutex_unlock(s_cam_mx);
            break;
        }
        fb = esp_camera_fb_get();
        if (!fb) {
            oih_mutex_unlock(s_cam_mx);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (fb->format == PIXFORMAT_JPEG) {
            jpg_buf = fb->buf;
            jpg_len = fb->len;
        } else if (!frame2jpg(fb, 80, &jpg_buf, &jpg_len)) {
            esp_camera_fb_return(fb);
            oih_mutex_unlock(s_cam_mx);
            break;
        }
        hlen = snprintf(hdr, sizeof(hdr), PART_HDR, (unsigned)jpg_len);
        rc = httpd_resp_send_chunk(req, hdr, hlen);
        if (rc == ESP_OK) {
            rc = httpd_resp_send_chunk(req, (const char *)jpg_buf, (ssize_t)jpg_len);
        }
        if (fb->format != PIXFORMAT_JPEG && jpg_buf) {
            free(jpg_buf);
        }
        esp_camera_fb_return(fb);
        oih_mutex_unlock(s_cam_mx);
        if (rc == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    return rc;
}

static cJSON *build_cam_status_locked(void)
{
    sensor_t *s = esp_camera_sensor_get();
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "name", s_cfg.name);
    cJSON_AddStringToObject(o, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(o, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(o, "preset", s_cfg.preset);
    cJSON_AddBoolToObject(o, "psram", has_psram());
    cJSON_AddBoolToObject(o, "has_led", s_led_ready);
    cJSON_AddNumberToObject(o, "led_intensity", s_led_intensity);
    if (s) {
        cJSON_AddNumberToObject(o, "sensor_pid", s->id.PID);
        cJSON_AddStringToObject(o, "sensor_name", sensor_name_from_pid(s->id.PID));
        cJSON_AddNumberToObject(o, "framesize", s->status.framesize);
        cJSON_AddNumberToObject(o, "quality", s->status.quality);
        cJSON_AddNumberToObject(o, "brightness", s->status.brightness);
        cJSON_AddNumberToObject(o, "contrast", s->status.contrast);
        cJSON_AddNumberToObject(o, "saturation", s->status.saturation);
        cJSON_AddNumberToObject(o, "special_effect", s->status.special_effect);
        cJSON_AddNumberToObject(o, "wb_mode", s->status.wb_mode);
        cJSON_AddNumberToObject(o, "awb", s->status.awb);
        cJSON_AddNumberToObject(o, "awb_gain", s->status.awb_gain);
        cJSON_AddNumberToObject(o, "aec", s->status.aec);
        cJSON_AddNumberToObject(o, "aec2", s->status.aec2);
        cJSON_AddNumberToObject(o, "ae_level", s->status.ae_level);
        cJSON_AddNumberToObject(o, "aec_value", s->status.aec_value);
        cJSON_AddNumberToObject(o, "agc", s->status.agc);
        cJSON_AddNumberToObject(o, "agc_gain", s->status.agc_gain);
        cJSON_AddNumberToObject(o, "gainceiling", s->status.gainceiling);
        cJSON_AddNumberToObject(o, "bpc", s->status.bpc);
        cJSON_AddNumberToObject(o, "wpc", s->status.wpc);
        cJSON_AddNumberToObject(o, "raw_gma", s->status.raw_gma);
        cJSON_AddNumberToObject(o, "lenc", s->status.lenc);
        cJSON_AddNumberToObject(o, "hmirror", s->status.hmirror);
        cJSON_AddNumberToObject(o, "vflip", s->status.vflip);
        cJSON_AddNumberToObject(o, "dcw", s->status.dcw);
        cJSON_AddNumberToObject(o, "colorbar", s->status.colorbar);
    }
    return o;
}

static esp_err_t send_cam_status(httpd_req_t *req)
{
    cJSON *o;
    char *text;
    esp_err_t rc;

    oih_mutex_lock(s_cam_mx);
    o = build_cam_status_locked();
    oih_mutex_unlock(s_cam_mx);
    if (!o) {
        return httpd_resp_send_500(req);
    }
    text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!text) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    rc = httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
    free(text);
    return rc;
}

static esp_err_t cam_status_get(httpd_req_t *req)
{
    return send_cam_status(req);
}

static int apply_control_kv_locked(sensor_t *s, const char *var, int val)
{
    if (!var || !var[0]) {
        return -1;
    }
    if (strcmp(var, "led_intensity") == 0) {
        led_set_intensity(val);
        return 0;
    }
    if (!s) {
        return -1;
    }
    if (strcmp(var, "framesize") == 0) {
        if (s->pixformat == PIXFORMAT_JPEG && s->set_framesize) {
            return s->set_framesize(s, (framesize_t)val);
        }
        return -1;
    }
    if (strcmp(var, "quality") == 0 && s->set_quality) return s->set_quality(s, val);
    if (strcmp(var, "contrast") == 0 && s->set_contrast) return s->set_contrast(s, val);
    if (strcmp(var, "brightness") == 0 && s->set_brightness) return s->set_brightness(s, val);
    if (strcmp(var, "saturation") == 0 && s->set_saturation) return s->set_saturation(s, val);
    if (strcmp(var, "gainceiling") == 0 && s->set_gainceiling) return s->set_gainceiling(s, (gainceiling_t)val);
    if (strcmp(var, "colorbar") == 0 && s->set_colorbar) return s->set_colorbar(s, val);
    if (strcmp(var, "awb") == 0 && s->set_whitebal) return s->set_whitebal(s, val);
    if (strcmp(var, "agc") == 0 && s->set_gain_ctrl) return s->set_gain_ctrl(s, val);
    if (strcmp(var, "aec") == 0 && s->set_exposure_ctrl) return s->set_exposure_ctrl(s, val);
    if (strcmp(var, "hmirror") == 0 && s->set_hmirror) return s->set_hmirror(s, val);
    if (strcmp(var, "vflip") == 0 && s->set_vflip) return s->set_vflip(s, val);
    if (strcmp(var, "awb_gain") == 0 && s->set_awb_gain) return s->set_awb_gain(s, val);
    if (strcmp(var, "agc_gain") == 0 && s->set_agc_gain) return s->set_agc_gain(s, val);
    if (strcmp(var, "aec_value") == 0 && s->set_aec_value) return s->set_aec_value(s, val);
    if (strcmp(var, "aec2") == 0 && s->set_aec2) return s->set_aec2(s, val);
    if (strcmp(var, "dcw") == 0 && s->set_dcw) return s->set_dcw(s, val);
    if (strcmp(var, "bpc") == 0 && s->set_bpc) return s->set_bpc(s, val);
    if (strcmp(var, "wpc") == 0 && s->set_wpc) return s->set_wpc(s, val);
    if (strcmp(var, "raw_gma") == 0 && s->set_raw_gma) return s->set_raw_gma(s, val);
    if (strcmp(var, "lenc") == 0 && s->set_lenc) return s->set_lenc(s, val);
    if (strcmp(var, "special_effect") == 0 && s->set_special_effect) return s->set_special_effect(s, val);
    if (strcmp(var, "wb_mode") == 0 && s->set_wb_mode) return s->set_wb_mode(s, val);
    if (strcmp(var, "ae_level") == 0 && s->set_ae_level) return s->set_ae_level(s, val);
    return -1;
}

static esp_err_t cam_control_get(httpd_req_t *req)
{
    char query[128], var[32], val_s[16];
    int res;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "var", var, sizeof(var)) != ESP_OK ||
        httpd_query_key_value(query, "val", val_s, sizeof(val_s)) != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_send(req, "missing var or val", HTTPD_RESP_USE_STRLEN);
    }
    oih_mutex_lock(s_cam_mx);
    res = apply_control_kv_locked(s_cam_ready ? esp_camera_sensor_get() : NULL, var, atoi(val_s));
    oih_mutex_unlock(s_cam_mx);
    if (res != 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_send(req, "unsupported control or value", HTTPD_RESP_USE_STRLEN);
    }
    return send_cam_status(req);
}

static esp_err_t cam_control_post(httpd_req_t *req)
{
    char body[512];
    int got = 0;
    cJSON *root, *var_it, *val_it, *cur;
    int applied = 0;

    if (req->content_len <= 0 || (size_t)req->content_len >= sizeof(body)) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_send(req, "invalid body", HTTPD_RESP_USE_STRLEN);
    }
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, (size_t)((int)req->content_len - got));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return ESP_FAIL;
        }
        got += n;
    }
    body[got] = '\0';
    root = cJSON_Parse(body);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_send(req, "invalid json", HTTPD_RESP_USE_STRLEN);
    }

    oih_mutex_lock(s_cam_mx);
    {
        sensor_t *s = s_cam_ready ? esp_camera_sensor_get() : NULL;
        var_it = cJSON_GetObjectItemCaseSensitive(root, "var");
        val_it = cJSON_GetObjectItemCaseSensitive(root, "val");
        if (cJSON_IsString(var_it) && (cJSON_IsNumber(val_it) || cJSON_IsBool(val_it))) {
            int v = cJSON_IsBool(val_it) ? (cJSON_IsTrue(val_it) ? 1 : 0) : val_it->valueint;
            if (apply_control_kv_locked(s, var_it->valuestring, v) == 0) {
                applied++;
            }
        } else {
            for (cur = root->child; cur; cur = cur->next) {
                if (!cur->string) {
                    continue;
                }
                if (cJSON_IsNumber(cur) || cJSON_IsBool(cur)) {
                    int v = cJSON_IsBool(cur) ? (cJSON_IsTrue(cur) ? 1 : 0) : cur->valueint;
                    if (apply_control_kv_locked(s, cur->string, v) == 0) {
                        applied++;
                    }
                }
            }
        }
    }
    oih_mutex_unlock(s_cam_mx);
    cJSON_Delete(root);
    if (applied == 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_send(req, "no valid control parameters", HTTPD_RESP_USE_STRLEN);
    }
    return send_cam_status(req);
}

/* ---------------- 启停 ---------------- */

static void stop_locked(void)
{
    unregister_mdns_locked();
    s_stop_stream = true;
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    oih_mutex_lock(s_cam_mx);
    if (s_cam_ready) {
        esp_camera_deinit();
        s_cam_ready = false;
    }
    led_stop();
    oih_mutex_unlock(s_cam_mx);
    s_running = false;
    s_sensor_name[0] = '\0';
}

static int start_locked(void)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = cam_index_get },
        { .uri = "/capture", .method = HTTP_GET, .handler = cam_capture_get },
        { .uri = "/stream", .method = HTTP_GET, .handler = cam_stream_get },
        { .uri = "/status", .method = HTTP_GET, .handler = cam_status_get },
        { .uri = "/control", .method = HTTP_GET, .handler = cam_control_get },
        { .uri = "/control", .method = HTTP_POST, .handler = cam_control_post },
    };
    camera_config_t cam;
    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    sensor_t *s;
    esp_err_t err;
    size_t i;
    bool psram = has_psram();

    stop_locked();
    s_error[0] = '\0';
    s_stop_stream = false;

    /* 启动前内存水位防线，避免低内存板上触发 OOM 崩溃重启 */
    {
        size_t free_dram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t min_dram = psram ? (20u * 1024u) : (48u * 1024u);
        if (free_dram < min_dram) {
            snprintf(s_error, sizeof(s_error),
                     "片内空闲内存不足（仅 %u 字节），已跳过启动 ESPCAM 以防系统重启", (unsigned)free_dram);
            ESP_LOGW(TAG, "%s", s_error);
            return -1;
        }
#if CONFIG_SPIRAM
        if (psram) {
            size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            if (free_psram < 128u * 1024u) {
                snprintf(s_error, sizeof(s_error),
                         "外置 PSRAM 空闲不足（仅 %u 字节），已跳过启动 ESPCAM", (unsigned)free_psram);
                ESP_LOGW(TAG, "%s", s_error);
                return -1;
            }
        }
#endif
    }

    memset(&cam, 0, sizeof(cam));
    cam.ledc_channel = LEDC_CHANNEL_0;
    cam.ledc_timer = LEDC_TIMER_0;
    cam.pin_pwdn = s_cfg.pins.pwdn;
    cam.pin_reset = s_cfg.pins.reset;
    cam.pin_xclk = s_cfg.pins.xclk;
    cam.pin_sccb_sda = s_cfg.pins.siod;
    cam.pin_sccb_scl = s_cfg.pins.sioc;
    cam.pin_d7 = s_cfg.pins.d7;
    cam.pin_d6 = s_cfg.pins.d6;
    cam.pin_d5 = s_cfg.pins.d5;
    cam.pin_d4 = s_cfg.pins.d4;
    cam.pin_d3 = s_cfg.pins.d3;
    cam.pin_d2 = s_cfg.pins.d2;
    cam.pin_d1 = s_cfg.pins.d1;
    cam.pin_d0 = s_cfg.pins.d0;
    cam.pin_vsync = s_cfg.pins.vsync;
    cam.pin_href = s_cfg.pins.href;
    cam.pin_pclk = s_cfg.pins.pclk;
    cam.xclk_freq_hz = s_cfg.xclk_hz;
    cam.pixel_format = PIXFORMAT_JPEG;
    if (psram) {
        cam.frame_size = FRAMESIZE_SVGA;
        cam.jpeg_quality = 12;
        cam.fb_count = 2;
        cam.fb_location = CAMERA_FB_IN_PSRAM;
        cam.grab_mode = CAMERA_GRAB_LATEST;
    } else {
        cam.frame_size = FRAMESIZE_QVGA;
        cam.jpeg_quality = 16;
        cam.fb_count = 1;
        cam.fb_location = CAMERA_FB_IN_DRAM;
        cam.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    }

    oih_mutex_lock(s_cam_mx);
    err = esp_camera_init(&cam);
    if (err != ESP_OK) {
        oih_mutex_unlock(s_cam_mx);
        snprintf(s_error, sizeof(s_error), "摄像头初始化失败：%s（请检查接线与引脚配置）", esp_err_to_name(err));
        ESP_LOGW(TAG, "%s", s_error);
        return -1;
    }
    s_cam_ready = true;
    s = esp_camera_sensor_get();
    if (s) {
        set_str(s_sensor_name, sizeof(s_sensor_name), sensor_name_from_pid(s->id.PID));
        if (s->id.PID == OV3660_PID) {
            if (s->set_vflip) s->set_vflip(s, 1);
            if (s->set_brightness) s->set_brightness(s, 1);
            if (s->set_saturation) s->set_saturation(s, -2);
        }
    }
    led_init(s_cfg.pins.led);
    oih_mutex_unlock(s_cam_mx);

    hcfg.server_port = (uint16_t)s_cfg.port;
    hcfg.ctrl_port = (uint16_t)(ESP_HTTPD_DEF_CTRL_PORT + 2);
    hcfg.lru_purge_enable = true;
    hcfg.max_open_sockets = 4;
    hcfg.stack_size = 6144;
    if (oih_pal_thread_stack_external()) {
        hcfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
    hcfg.max_uri_handlers = 8;
    err = httpd_start(&s_httpd, &hcfg);
    if (err != ESP_OK) {
        snprintf(s_error, sizeof(s_error), "ESPCAM HTTP 服务启动失败（端口 %d）：%s", s_cfg.port, esp_err_to_name(err));
        ESP_LOGE(TAG, "%s", s_error);
        stop_locked();
        return -1;
    }
    for (i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(s_httpd, &routes[i]);
    }
    s_running = true;
    register_mdns_locked();
    ESP_LOGI(TAG, "ESPCAM 已启动（传感器 %s，端口 %d，模型 %s）", s_sensor_name[0] ? s_sensor_name : "?",
             s_cfg.port, OIH_ESPCAM_MODEL);
    return 0;
}

static int save_cfg_locked(const espcam_cfg_t *cfg)
{
    cJSON *ser = espcam_cfg_to_cjson(cfg);
    char *text = ser ? cJSON_PrintUnformatted(ser) : NULL;
    int rc;

    cJSON_Delete(ser);
    if (!text) {
        return OIH_STORE_ERR_IO;
    }
    rc = app_config_set_str(OIH_ESPCAM_NVS_KEY, text);
    free(text);
    return rc;
}

static void ensure_init_locked(void)
{
    char raw[512];
    if (s_inited) {
        return;
    }
    espcam_cfg_default(&s_cfg, CONFIG_IDF_TARGET);
    if (app_config_get_str(OIH_ESPCAM_NVS_KEY, raw, sizeof(raw)) == 1) {
        char ignore[64];
        espcam_cfg_apply_json(&s_cfg, raw, ignore, sizeof(ignore));
    }
    s_inited = true;
}

bool svc_espcam_supported(void)
{
    return true;
}

bool svc_espcam_active_resources(int *port_out, uint64_t *pins_out)
{
    bool active = false;
    int port = 0;
    uint64_t pins = 0;

    if (!s_mx) {
        if (port_out) *port_out = 0;
        if (pins_out) *pins_out = 0;
        return false;
    }
    oih_mutex_lock(s_mx);
    ensure_init_locked();
    if (s_running || s_cfg.enabled) {
        active = true;
        port = s_cfg.port;
        pins = espcam_cfg_pin_mask(&s_cfg);
    }
    oih_mutex_unlock(s_mx);
    if (port_out) *port_out = port;
    if (pins_out) *pins_out = pins;
    return active;
}

void svc_espcam_mark_verified(void)
{
    if (!s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_inited && s_cfg.enabled && s_running && !s_cfg.verified) {
        s_cfg.verified = true;
        (void)save_cfg_locked(&s_cfg);
    }
    oih_mutex_unlock(s_mx);
}

void svc_espcam_init(void)
{
    int peer_port = 0;
    uint64_t peer_pins = 0;

    if (!s_mx) {
        s_mx = oih_mutex_new();
    }
    if (!s_cam_mx) {
        s_cam_mx = oih_mutex_new();
    }
    if (!s_mx || !s_cam_mx) {
        return;
    }
    (void)svc_nas_active_resources(&peer_port, &peer_pins);

    oih_mutex_lock(s_mx);
    ensure_init_locked();
    if (svc_guard_esp_is_tripped(SVC_GUARD_ESPCAM, "ESPCAM", s_error, sizeof(s_error))) {
        if (s_cfg.enabled || s_cfg.verified) {
            s_cfg.enabled = false;
            s_cfg.verified = false;
            (void)save_cfg_locked(&s_cfg);
        }
        ESP_LOGE(TAG, "%s", s_error);
        oih_mutex_unlock(s_mx);
        return;
    }
    if (s_cfg.enabled) {
        svc_gpio_caps_t caps;
        char val_err[128];
        svc_guard_esp_build_gpio_caps(0, &caps);
        if (espcam_cfg_validate_ex(&s_cfg, &caps, app_config_http_port(),
                                   peer_port, peer_pins, "迷你 NAS",
                                   val_err, sizeof(val_err)) != 0) {
            snprintf(s_error, sizeof(s_error), "已拦截不安全的 ESPCAM 配置并自动关闭：%s", val_err);
            ESP_LOGE(TAG, "%s", s_error);
            s_cfg.enabled = false;
            s_cfg.verified = false;
            (void)save_cfg_locked(&s_cfg);
            oih_mutex_unlock(s_mx);
            return;
        }
        svc_guard_esp_begin(SVC_GUARD_ESPCAM, !s_cfg.verified);
        {
            int rc = start_locked();
            svc_guard_esp_end(SVC_GUARD_ESPCAM, rc == 0, s_cfg.verified);
        }
    }
    oih_mutex_unlock(s_mx);
}

void svc_espcam_refresh_mdns(void)
{
    if (!s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_running) {
        register_mdns_locked();
    }
    oih_mutex_unlock(s_mx);
}

cJSON *svc_espcam_status_cjson(bool include_presets)
{
    cJSON *o, *cfg_j;

    if (!s_mx) {
        svc_espcam_init();
    }
    if (!s_mx) {
        return NULL;
    }
    oih_mutex_lock(s_mx);
    ensure_init_locked();
    o = cJSON_CreateObject();
    cfg_j = espcam_cfg_to_cjson(&s_cfg);
    if (!o || !cfg_j) {
        cJSON_Delete(o);
        cJSON_Delete(cfg_j);
        oih_mutex_unlock(s_mx);
        return NULL;
    }
    cJSON_AddStringToObject(o, "id", "espcam");
    cJSON_AddStringToObject(o, "model", OIH_ESPCAM_MODEL);
    cJSON_AddStringToObject(o, "mdns_type", ESPCAM_SERVICE);
    cJSON_AddBoolToObject(o, "supported", true);
    cJSON_AddBoolToObject(o, "enabled", s_cfg.enabled);
    cJSON_AddBoolToObject(o, "running", s_running);
    cJSON_AddBoolToObject(o, "tripped", svc_guard_esp_is_tripped(SVC_GUARD_ESPCAM, "ESPCAM", NULL, 0));
    cJSON_AddNumberToObject(o, "port", s_cfg.port);
    cJSON_AddStringToObject(o, "name", s_cfg.name);
    cJSON_AddStringToObject(o, "sensor", s_sensor_name);
    cJSON_AddStringToObject(o, "error", s_error);
    cJSON_AddItemToObject(o, "config", cfg_j);
    if (include_presets) {
        cJSON *presets = espcam_presets_to_cjson_for_target(CONFIG_IDF_TARGET);
        if (presets) {
            cJSON_AddItemToObject(o, "presets", presets);
        }
    }
    oih_mutex_unlock(s_mx);
    return o;
}

int svc_espcam_configure_json(const char *json, char *err, size_t err_cap)
{
    espcam_cfg_t prev, next;
    svc_gpio_caps_t caps;
    int peer_port = 0, zb_port = 0;
    uint64_t peer_pins = 0, zb_pins = 0;
    uint64_t self_owned;
    int rc;

    if (!s_mx) {
        svc_espcam_init();
    }
    if (!s_mx) {
        set_str(err, err_cap, "服务尚未初始化");
        return -1;
    }
    (void)svc_nas_active_resources(&peer_port, &peer_pins);
    (void)svc_zbthread_active_resources(&zb_port, &zb_pins);

    oih_mutex_lock(s_mx);
    ensure_init_locked();
    prev = s_cfg;
    next = s_cfg;
    if (espcam_cfg_apply_json(&next, json, err, err_cap) != 0) {
        oih_mutex_unlock(s_mx);
        return -1;
    }
    self_owned = s_running ? espcam_cfg_pin_mask(&s_cfg) : 0;
    svc_guard_esp_build_gpio_caps(self_owned, &caps);
    if (espcam_cfg_validate_ex(&next, &caps, app_config_http_port(),
                               next.enabled ? peer_port : 0,
                               next.enabled ? peer_pins : 0, "迷你 NAS",
                               err, err_cap) != 0 ||
        (next.enabled && (zb_port > 0 || zb_pins != 0) &&
         espcam_cfg_validate_ex(&next, &caps, app_config_http_port(),
                                zb_port, zb_pins, "ZigBee/Thread 网关",
                                err, err_cap) != 0)) {
        oih_mutex_unlock(s_mx);
        return -1;
    }

    svc_guard_esp_clear_tripped(SVC_GUARD_ESPCAM);
    if (!next.enabled) {
        stop_locked();
        svc_guard_esp_stop(SVC_GUARD_ESPCAM);
        next.verified = false;
        rc = save_cfg_locked(&next);
        if (rc != OIH_STORE_OK) {
            oih_mutex_unlock(s_mx);
            set_str(err, err_cap, "保存配置到 NVS 失败");
            return -1;
        }
        s_cfg = next;
        s_error[0] = '\0';
        oih_mutex_unlock(s_mx);
        if (err && err_cap > 0) {
            err[0] = '\0';
        }
        return 0;
    }

    /* 先以保护态尝试启动硬件，确认不会崩溃或启动失败后再把 enabled=true 写入 NVS */
    next.verified = false;
    s_cfg = next;
    s_error[0] = '\0';
    svc_guard_esp_begin(SVC_GUARD_ESPCAM, true);
    rc = start_locked();
    svc_guard_esp_end(SVC_GUARD_ESPCAM, rc == 0, false);

    if (rc != 0) {
        /* 硬件初始化或端口绑定失败：保留用户填写的引脚与参数，但自动回退为关闭状态防止下次开机反复尝试 */
        s_cfg.enabled = false;
        s_cfg.verified = false;
        (void)save_cfg_locked(&s_cfg);
        oih_mutex_unlock(s_mx);
        if (err && err_cap > 0) {
            err[0] = '\0';
        }
        return 0;
    }

    if (save_cfg_locked(&s_cfg) != OIH_STORE_OK) {
        stop_locked();
        svc_guard_esp_stop(SVC_GUARD_ESPCAM);
        s_cfg = prev;
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "保存配置到 NVS 失败");
        return -1;
    }
    oih_mutex_unlock(s_mx);
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

#else /* !CONFIG_OIH_APP_ESPCAM */

bool svc_espcam_supported(void)
{
    return false;
}

void svc_espcam_init(void)
{
}

void svc_espcam_refresh_mdns(void)
{
}

bool svc_espcam_active_resources(int *port_out, uint64_t *pins_out)
{
    if (port_out) *port_out = 0;
    if (pins_out) *pins_out = 0;
    return false;
}

void svc_espcam_mark_verified(void)
{
}

cJSON *svc_espcam_status_cjson(bool include_presets)
{
    espcam_cfg_t def;
    cJSON *o = cJSON_CreateObject();
    cJSON *cfg_j;

    espcam_cfg_default(&def, CONFIG_IDF_TARGET);
    cfg_j = espcam_cfg_to_cjson(&def);
    if (!o || !cfg_j) {
        cJSON_Delete(o);
        cJSON_Delete(cfg_j);
        return NULL;
    }
    cJSON_AddStringToObject(o, "id", "espcam");
    cJSON_AddStringToObject(o, "model", OIH_ESPCAM_MODEL);
    cJSON_AddStringToObject(o, "mdns_type", ESPCAM_SERVICE);
    cJSON_AddBoolToObject(o, "supported", false);
    cJSON_AddBoolToObject(o, "enabled", false);
    cJSON_AddBoolToObject(o, "running", false);
    cJSON_AddBoolToObject(o, "tripped", false);
    cJSON_AddNumberToObject(o, "port", def.port);
    cJSON_AddStringToObject(o, "name", def.name);
    cJSON_AddStringToObject(o, "sensor", "");
    cJSON_AddStringToObject(o, "error", "当前芯片不支持内置 ESPCAM 服务");
    cJSON_AddItemToObject(o, "config", cfg_j);
    if (include_presets) {
        cJSON *presets = espcam_presets_to_cjson_for_target(CONFIG_IDF_TARGET);
        if (presets) {
            cJSON_AddItemToObject(o, "presets", presets);
        }
    }
    return o;
}

int svc_espcam_configure_json(const char *json, char *err, size_t err_cap)
{
    (void)json;
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "当前芯片不支持内置 ESPCAM 服务");
    }
    return -1;
}

#endif /* CONFIG_OIH_APP_ESPCAM */
