/*
 * GetSystemStatus 所需的系统信息（POSIX）。
 * Linux/Android 读 /proc；macOS 与 BSD 用 sysctl；取不到的字段保持 0/空。
 * 字段含义对齐 gateway-go 使用的 gopsutil。
 */
#if !defined(_GNU_SOURCE) && defined(__linux__)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "oih/oih_pal.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/statvfs.h>
#include <sys/utsname.h>

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || \
    defined(__DragonFly__)
#define OIH_BSD_LIKE 1
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <ifaddrs.h>
#include <net/if.h>
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i]; i++) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

static void add_disk(oih_sysinfo_t *si, const char *mount)
{
    struct statvfs vfs;
    int i;

    if (si->n_disks >= OIH_SYS_MAX_DISKS) {
        return;
    }
    for (i = 0; i < si->n_disks; i++) {
        if (strcmp(si->disks[i].mount, mount) == 0) {
            return;
        }
    }
    if (statvfs(mount, &vfs) != 0 || vfs.f_blocks == 0) {
        return;
    }
    i = si->n_disks++;
    copy_str(si->disks[i].mount, sizeof(si->disks[i].mount), mount);
    si->disks[i].total = (uint64_t)vfs.f_blocks * (uint64_t)vfs.f_frsize;
    si->disks[i].free = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    si->disks[i].used = (uint64_t)(vfs.f_blocks - vfs.f_bfree) * (uint64_t)vfs.f_frsize;
    if (si->disks[i].used + si->disks[i].free > 0) {
        si->disks[i].used_percent =
            100.0 * (double)si->disks[i].used / (double)(si->disks[i].used + si->disks[i].free);
    }
}

#if defined(__linux__)

/* 读 "Key:   value kB" 形式的行 */
static uint64_t meminfo_kb(const char *text, const char *key)
{
    const char *p = text;
    size_t klen = strlen(key);
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
            return (uint64_t)strtoull(p + klen + 1, NULL, 10);
        }
        p = strchr(p, '\n');
        if (p) {
            p++;
        }
    }
    return 0;
}

static char *read_file(const char *path, size_t max)
{
    FILE *f = fopen(path, "r");
    char *buf;
    size_t n;
    if (!f) {
        return NULL;
    }
    buf = (char *)malloc(max + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    n = fread(buf, 1, max, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void linux_host(oih_sysinfo_t *si)
{
    char *text;
    DIR *d;

    text = read_file("/proc/uptime", 128);
    if (text) {
        si->uptime = (uint64_t)strtod(text, NULL);
        free(text);
    }
    if (si->uptime > 0) {
        si->boot_time = (uint64_t)time(NULL) - si->uptime;
    }
    d = opendir("/proc");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (isdigit((unsigned char)e->d_name[0])) {
                si->procs++;
            }
        }
        closedir(d);
    }
    /* 发行版信息：/etc/os-release 的 ID 与 VERSION_ID */
    text = read_file("/etc/os-release", 4096);
    if (text) {
        char *line = text;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            char *val = NULL;
            char *dst = NULL;
            size_t cap = 0;
            if (nl) {
                *nl = '\0';
            }
            if (strncmp(line, "ID=", 3) == 0) {
                val = line + 3;
                dst = si->platform;
                cap = sizeof(si->platform);
            } else if (strncmp(line, "VERSION_ID=", 11) == 0) {
                val = line + 11;
                dst = si->platform_version;
                cap = sizeof(si->platform_version);
            }
            if (val) {
                size_t vl = strlen(val);
                if (vl >= 2 && (val[0] == '"' || val[0] == '\'') && val[vl - 1] == val[0]) {
                    val[vl - 1] = '\0';
                    val++;
                }
                copy_str(dst, cap, val);
            }
            line = nl ? nl + 1 : NULL;
        }
        free(text);
    }
}

static void linux_mem(oih_sysinfo_t *si)
{
    char *text = read_file("/proc/meminfo", 8192);
    uint64_t total, freem, avail, buffers, cached, sreclaim, shmem;
    if (!text) {
        return;
    }
    total = meminfo_kb(text, "MemTotal") * 1024u;
    freem = meminfo_kb(text, "MemFree") * 1024u;
    avail = meminfo_kb(text, "MemAvailable") * 1024u;
    buffers = meminfo_kb(text, "Buffers") * 1024u;
    cached = meminfo_kb(text, "Cached") * 1024u;
    sreclaim = meminfo_kb(text, "SReclaimable") * 1024u;
    shmem = meminfo_kb(text, "Shmem") * 1024u;
    free(text);

    cached += sreclaim; /* 与 gopsutil 一致 */
    if (avail == 0) {
        avail = freem + buffers + cached;
    }
    si->mem_total = total;
    si->mem_free = freem;
    si->mem_available = avail;
    si->mem_buffers = buffers;
    si->mem_cached = cached;
    si->mem_shared = shmem;
    si->mem_used = total > freem + buffers + cached ? total - freem - buffers - cached : 0;
    if (total > 0) {
        si->mem_used_percent = 100.0 * (double)si->mem_used / (double)total;
    }
}

static void linux_cpus(oih_sysinfo_t *si)
{
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[512];
    int cur = -1;

    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        char *val;
        size_t vl;
        if (!colon) {
            continue;
        }
        val = colon + 1;
        while (*val == ' ' || *val == '\t') {
            val++;
        }
        vl = strlen(val);
        while (vl > 0 && (val[vl - 1] == '\n' || val[vl - 1] == '\r')) {
            val[--vl] = '\0';
        }
        if (strncmp(line, "processor", 9) == 0) {
            if (si->n_cpus >= OIH_SYS_MAX_CPUS) {
                break;
            }
            cur = si->n_cpus++;
            si->cpus[cur].cpu = (int32_t)atoi(val) + 1;
            si->cpus[cur].cores = 1;
        } else if (cur >= 0) {
            if (strncmp(line, "model name", 10) == 0 ||
                (si->cpus[cur].model[0] == '\0' &&
                 (strncmp(line, "Hardware", 8) == 0 || strncmp(line, "cpu model", 9) == 0 ||
                  strncmp(line, "system type", 11) == 0))) {
                copy_str(si->cpus[cur].model, sizeof(si->cpus[cur].model), val);
            } else if (strncmp(line, "cpu cores", 9) == 0) {
                si->cpus[cur].cores = (int32_t)atoi(val);
            }
        }
    }
    fclose(f);
}

static void linux_net(oih_sysinfo_t *si)
{
    FILE *f = fopen("/proc/net/dev", "r");
    char line[512];
    uint64_t rx_b = 0, rx_p = 0, tx_b = 0, tx_p = 0;

    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        unsigned long long v[16];
        int n;
        if (!colon) {
            continue;
        }
        n = sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3],
                   &v[4], &v[5], &v[6], &v[7], &v[8], &v[9]);
        if (n == 10) {
            rx_b += v[0];
            rx_p += v[1];
            tx_b += v[8];
            tx_p += v[9];
        }
    }
    fclose(f);
    /* 与 gopsutil 的 IOCounters(false) 一致：只给出汇总项 "all" */
    si->n_ios = 1;
    copy_str(si->ios[0].name, sizeof(si->ios[0].name), "all");
    si->ios[0].bytes_recv = rx_b;
    si->ios[0].packets_recv = rx_p;
    si->ios[0].bytes_sent = tx_b;
    si->ios[0].packets_sent = tx_p;
}

static void linux_disks(oih_sysinfo_t *si)
{
    FILE *f = fopen("/proc/mounts", "r");
    char line[1024];

    if (!f) {
        add_disk(si, "/");
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char dev[256], mnt[256], fs[64];
        if (sscanf(line, "%255s %255s %63s", dev, mnt, fs) != 3) {
            continue;
        }
        /* 只列物理设备上的文件系统 */
        if (strncmp(dev, "/dev/", 5) != 0 || strncmp(dev, "/dev/loop", 9) == 0) {
            continue;
        }
        add_disk(si, mnt);
    }
    fclose(f);
    if (si->n_disks == 0) {
        add_disk(si, "/");
    }
}

#endif /* __linux__ */

#if defined(OIH_BSD_LIKE)

static void bsd_host(oih_sysinfo_t *si)
{
    struct timeval boot;
    size_t len = sizeof(boot);
    int mib[2] = { CTL_KERN, KERN_BOOTTIME };

    if (sysctl(mib, 2, &boot, &len, NULL, 0) == 0 && boot.tv_sec > 0) {
        time_t now = time(NULL);
        si->boot_time = (uint64_t)boot.tv_sec;
        si->uptime = now > boot.tv_sec ? (uint64_t)(now - boot.tv_sec) : 0;
    }
#if defined(__APPLE__)
    {
        char ver[64];
        size_t vlen = sizeof(ver);
        int pmib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL };
        size_t plen = 0;
        if (sysctlbyname("kern.osproductversion", ver, &vlen, NULL, 0) == 0) {
            copy_str(si->platform_version, sizeof(si->platform_version), ver);
        }
        copy_str(si->platform, sizeof(si->platform), "darwin");
        /* 进程数：按进程表大小估算（每项为 struct kinfo_proc） */
        if (sysctl(pmib, 3, NULL, &plen, NULL, 0) == 0) {
            si->procs = (uint64_t)(plen / sizeof(struct kinfo_proc));
        }
    }
#endif
}

static void bsd_mem(oih_sysinfo_t *si)
{
#if defined(__APPLE__)
    uint64_t total = 0;
    size_t len = sizeof(total);
    vm_statistics64_data_t vm;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_size_t page = 0;
    mach_port_t host = mach_host_self();

    if (sysctlbyname("hw.memsize", &total, &len, NULL, 0) == 0) {
        si->mem_total = total;
    }
    host_page_size(host, &page);
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS) {
        uint64_t freem = (uint64_t)vm.free_count * page;
        uint64_t inactive = (uint64_t)vm.inactive_count * page;
        si->mem_free = freem;
        si->mem_available = freem + inactive;
        si->mem_cached = (uint64_t)vm.external_page_count * page;
        si->mem_used = si->mem_total > si->mem_available ? si->mem_total - si->mem_available : 0;
        if (si->mem_total > 0) {
            si->mem_used_percent = 100.0 * (double)si->mem_used / (double)si->mem_total;
        }
    }
    mach_port_deallocate(mach_task_self(), host);
#else
    unsigned long physmem = 0;
    size_t len = sizeof(physmem);
    if (sysctlbyname("hw.physmem", &physmem, &len, NULL, 0) == 0) {
        si->mem_total = (uint64_t)physmem;
    }
#endif
}

static void bsd_cpus(oih_sysinfo_t *si)
{
    char model[96] = "";
    size_t len = sizeof(model);
    int cores = 0;
    size_t clen = sizeof(cores);

#if defined(__APPLE__)
    if (sysctlbyname("machdep.cpu.brand_string", model, &len, NULL, 0) != 0) {
        model[0] = '\0';
    }
    if (sysctlbyname("hw.physicalcpu", &cores, &clen, NULL, 0) != 0) {
        cores = 0;
    }
#else
    if (sysctlbyname("hw.model", model, &len, NULL, 0) != 0) {
        model[0] = '\0';
    }
    if (sysctlbyname("hw.ncpu", &cores, &clen, NULL, 0) != 0) {
        cores = 0;
    }
#endif
    /* gopsutil 在这些系统上只给出一项 */
    si->n_cpus = 1;
    si->cpus[0].cpu = 1;
    si->cpus[0].cores = (int32_t)cores;
    copy_str(si->cpus[0].model, sizeof(si->cpus[0].model), model);
}

static void bsd_net(oih_sysinfo_t *si)
{
    struct ifaddrs *ifa = NULL, *it;
    uint64_t rx_b = 0, rx_p = 0, tx_b = 0, tx_p = 0;

    if (getifaddrs(&ifa) != 0) {
        return;
    }
    for (it = ifa; it; it = it->ifa_next) {
        if (it->ifa_addr && it->ifa_addr->sa_family == AF_LINK && it->ifa_data) {
            const struct if_data *d = (const struct if_data *)it->ifa_data;
            rx_b += d->ifi_ibytes;
            rx_p += d->ifi_ipackets;
            tx_b += d->ifi_obytes;
            tx_p += d->ifi_opackets;
        }
    }
    freeifaddrs(ifa);
    si->n_ios = 1;
    copy_str(si->ios[0].name, sizeof(si->ios[0].name), "all");
    si->ios[0].bytes_recv = rx_b;
    si->ios[0].packets_recv = rx_p;
    si->ios[0].bytes_sent = tx_b;
    si->ios[0].packets_sent = tx_p;
}

static void bsd_disks(oih_sysinfo_t *si)
{
#if defined(__NetBSD__)
    add_disk(si, "/");
#else
    struct statfs *mnts = NULL;
    int n = getmntinfo(&mnts, MNT_NOWAIT);
    int i;
    for (i = 0; i < n; i++) {
        if (strncmp(mnts[i].f_mntfromname, "/dev/", 5) != 0) {
            continue;
        }
        add_disk(si, mnts[i].f_mntonname);
    }
    if (si->n_disks == 0) {
        add_disk(si, "/");
    }
#endif
}

#endif /* OIH_BSD_LIKE */

int oih_pal_sysinfo(oih_sysinfo_t *si)
{
    struct utsname un;

    memset(si, 0, sizeof(*si));
    copy_str(si->os, sizeof(si->os), oih_pal_os());
    if (strcmp(si->os, "android") == 0) {
        copy_str(si->os, sizeof(si->os), "linux"); /* gopsutil 报告的是内核类型 */
        copy_str(si->platform, sizeof(si->platform), "android");
    }
    if (gethostname(si->hostname, sizeof(si->hostname)) != 0) {
        si->hostname[0] = '\0';
    }
    si->hostname[sizeof(si->hostname) - 1] = '\0'; /* 被截断时不保证有结尾的 NUL */
    if (uname(&un) == 0) {
        copy_str(si->kernel_arch, sizeof(si->kernel_arch), un.machine);
        copy_str(si->kernel_version, sizeof(si->kernel_version), un.release);
    }
#if defined(__linux__)
    linux_host(si);
    linux_mem(si);
    linux_cpus(si);
    linux_net(si);
    linux_disks(si);
#elif defined(OIH_BSD_LIKE)
    bsd_host(si);
    bsd_mem(si);
    bsd_cpus(si);
    bsd_net(si);
    bsd_disks(si);
#endif
    return OIH_OK;
}
