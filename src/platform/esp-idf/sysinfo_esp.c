/*
 * 系统信息（GetSystemStatus 子服务）的 ESP32 版本。
 *
 * 字段含义沿用 gateway-go（gopsutil），取值按单片机的实际情况给出：
 *   hosts  运行时长、任务数、芯片型号、ESP-IDF 与 FreeRTOS 版本；
 *   mems   堆内存（total 为默认堆的总容量，free / available 为当前空闲；
 *          buffers / shared / cached 没有对应概念，为 0）；
 *   cpus   每个核一条；
 *   ios    不提供（lwIP 默认不编入按接口的收发统计）；
 *   disks  Flash 上的分区：运行中的 app 分区（已用 = 镜像大小）与 NVS 分区（按条目折算）。
 */
#include "oih/oih_pal.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "pal_esp.h"

static void add_disk(oih_sysinfo_t *out, const char *name, uint64_t total, uint64_t used)
{
    int i = out->n_disks;
    if (i >= OIH_SYS_MAX_DISKS || total == 0) {
        return;
    }
    if (used > total) {
        used = total;
    }
    snprintf(out->disks[i].mount, sizeof(out->disks[i].mount), "%s", name);
    out->disks[i].total = total;
    out->disks[i].used = used;
    out->disks[i].free = total - used;
    out->disks[i].used_percent = (double)used * 100.0 / (double)total;
    out->n_disks++;
}

/* 运行中的 app 镜像大小：只在第一次查询时读一次 Flash。
 * 读 Flash 会关缓存，调用方栈可能在 PSRAM，所以改到片内栈上，结果再抄回来。 */
typedef struct {
    esp_partition_pos_t pos;
    uint32_t len;
    int ok;
} image_job_t;

static int image_job(void *p)
{
    image_job_t *a = (image_job_t *)p;
    esp_partition_pos_t pos = a->pos;
    esp_image_metadata_t meta;
    if (esp_image_get_metadata(&pos, &meta) == ESP_OK) {
        a->len = meta.image_len;
        a->ok = 1;
    }
    return 0;
}

static uint32_t running_image_size(const esp_partition_t *part)
{
    static uint32_t cached;
    if (cached == 0 && part) {
        image_job_t a;
        memset(&a, 0, sizeof(a));
        a.pos.offset = part->address;
        a.pos.size = part->size;
        oih_esp_call_internal(image_job, &a);
        if (a.ok) {
            cached = a.len;
        }
    }
    return cached;
}

typedef struct {
    nvs_stats_t stats;
    esp_err_t err;
} nvs_stats_job_t;

static int nvs_stats_job(void *p)
{
    nvs_stats_job_t *a = (nvs_stats_job_t *)p;
    nvs_stats_t stats;
    esp_err_t err = nvs_get_stats(NULL, &stats);
    a->err = err;
    if (err == ESP_OK) {
        a->stats = stats;
    }
    return 0;
}

int oih_pal_sysinfo(oih_sysinfo_t *out)
{
    esp_chip_info_t chip;
    const esp_partition_t *running;
    nvs_stats_t nvs;
    uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000);
    int64_t now = oih_pal_unix_time();
    size_t total, free_now;
    int i;

    memset(&nvs, 0, sizeof(nvs));
    memset(out, 0, sizeof(*out));
    esp_chip_info(&chip);

    /* ---- hosts ---- */
    out->uptime = uptime_s;
    out->boot_time = now > 0 && (uint64_t)now > uptime_s ? (uint64_t)now - uptime_s : 0; /* 未校时为 0 */
    out->procs = (uint64_t)uxTaskGetNumberOfTasks();
#ifdef CONFIG_LWIP_LOCAL_HOSTNAME
    snprintf(out->hostname, sizeof(out->hostname), "%s", CONFIG_LWIP_LOCAL_HOSTNAME); /* lwIP 的缺省主机名 */
#endif
    snprintf(out->os, sizeof(out->os), "%s", oih_pal_os());
    snprintf(out->platform, sizeof(out->platform), "%s", CONFIG_IDF_TARGET);
    snprintf(out->platform_version, sizeof(out->platform_version), "rev v%u.%u", (unsigned)(chip.revision / 100),
             (unsigned)(chip.revision % 100));
    snprintf(out->kernel_arch, sizeof(out->kernel_arch), "%s", oih_pal_arch());
    snprintf(out->kernel_version, sizeof(out->kernel_version), "ESP-IDF %s / FreeRTOS %s", esp_get_idf_version(),
             tskKERNEL_VERSION_NUMBER);

    /* ---- mems：默认堆（含启用后的 PSRAM） ---- */
    total = heap_caps_get_total_size(MALLOC_CAP_DEFAULT);
    free_now = heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
    if (free_now > total) {
        free_now = total;
    }
    out->mem_total = total;
    out->mem_free = free_now;
    out->mem_available = free_now;
    out->mem_used = total - free_now;
    out->mem_used_percent = total > 0 ? (double)(total - free_now) * 100.0 / (double)total : 0.0;

    /* ---- cpus ---- */
    for (i = 0; i < (int)chip.cores && i < OIH_SYS_MAX_CPUS; i++) {
        out->cpus[i].cpu = i + 1;
        out->cpus[i].cores = 1;
        snprintf(out->cpus[i].model, sizeof(out->cpus[i].model), "%s%s%s%s", CONFIG_IDF_TARGET,
                 (chip.features & CHIP_FEATURE_WIFI_BGN) ? " WiFi" : "", (chip.features & CHIP_FEATURE_BLE) ? " BLE" : "",
                 (chip.features & CHIP_FEATURE_IEEE802154) ? " 802.15.4" : "");
    }
    out->n_cpus = i;

    /* ---- disks ---- */
    running = esp_ota_get_running_partition();
    if (running) {
        char name[32];
        snprintf(name, sizeof(name), "app:%s", running->label);
        add_disk(out, name, running->size, running_image_size(running));
    }
    {
        nvs_stats_job_t job;
        memset(&job, 0, sizeof(job));
        job.err = ESP_FAIL;
        oih_esp_call_internal(nvs_stats_job, &job);
        if (job.err == ESP_OK) {
            nvs = job.stats;
        }
    }
    if (nvs.total_entries > 0) {
        /* NVS 以 32 字节的条目计 */
        add_disk(out, "nvs", (uint64_t)nvs.total_entries * 32u, (uint64_t)nvs.used_entries * 32u);
    }
    return OIH_OK;
}
