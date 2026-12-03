/*
 * GetSystemStatus 所需的系统信息（Windows）。取不到的字段保持 0/空。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iphlpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <tlhelp32.h>

#include "oih/oih_pal.h"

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

typedef LONG(WINAPI *rtl_get_version_fn)(OSVERSIONINFOW *);

static void win_host(oih_sysinfo_t *si)
{
    SYSTEM_INFO sys;
    HANDLE snap;
    HMODULE ntdll;
    DWORD name_len = (DWORD)sizeof(si->hostname);

    if (!GetComputerNameExA(ComputerNameDnsHostname, si->hostname, &name_len)) {
        si->hostname[0] = '\0';
    }
    si->uptime = (uint64_t)(GetTickCount64() / 1000u);
    si->boot_time = (uint64_t)time(NULL) - si->uptime;
    copy_str(si->os, sizeof(si->os), "windows");
    copy_str(si->platform, sizeof(si->platform), "Microsoft Windows");

    /* GetVersionEx 会按清单"撒谎"，RtlGetVersion 给出真实版本 */
    ntdll = GetModuleHandleA("ntdll.dll");
    if (ntdll) {
        FARPROC proc = GetProcAddress(ntdll, "RtlGetVersion");
        if (proc) {
            rtl_get_version_fn fn;
            OSVERSIONINFOW vi;
            memcpy(&fn, &proc, sizeof(fn));
            memset(&vi, 0, sizeof(vi));
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0) {
                snprintf(si->platform_version, sizeof(si->platform_version), "%lu.%lu.%lu",
                         (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion,
                         (unsigned long)vi.dwBuildNumber);
                copy_str(si->kernel_version, sizeof(si->kernel_version), si->platform_version);
            }
        }
    }

    GetNativeSystemInfo(&sys);
    switch (sys.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: copy_str(si->kernel_arch, sizeof(si->kernel_arch), "x86_64"); break;
    case PROCESSOR_ARCHITECTURE_INTEL: copy_str(si->kernel_arch, sizeof(si->kernel_arch), "x86"); break;
    case PROCESSOR_ARCHITECTURE_ARM: copy_str(si->kernel_arch, sizeof(si->kernel_arch), "arm"); break;
#ifdef PROCESSOR_ARCHITECTURE_ARM64
    case PROCESSOR_ARCHITECTURE_ARM64: copy_str(si->kernel_arch, sizeof(si->kernel_arch), "arm64"); break;
#endif
    default: break;
    }

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(pe);
        if (Process32First(snap, &pe)) {
            do {
                si->procs++;
            } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
    }
}

static void win_mem(oih_sysinfo_t *si)
{
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        si->mem_total = (uint64_t)ms.ullTotalPhys;
        si->mem_available = (uint64_t)ms.ullAvailPhys;
        si->mem_free = (uint64_t)ms.ullAvailPhys;
        si->mem_used = si->mem_total - si->mem_available;
        if (si->mem_total > 0) {
            si->mem_used_percent = 100.0 * (double)si->mem_used / (double)si->mem_total;
        }
    }
}

static void win_cpus(oih_sysinfo_t *si)
{
    SYSTEM_INFO sys;
    HKEY key;
    char model[96] = "";

    GetNativeSystemInfo(&sys);
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key) ==
        ERROR_SUCCESS) {
        DWORD type = 0, size = sizeof(model) - 1;
        if (RegQueryValueExA(key, "ProcessorNameString", NULL, &type, (LPBYTE)model, &size) != ERROR_SUCCESS ||
            type != REG_SZ) {
            model[0] = '\0';
        }
        model[sizeof(model) - 1] = '\0';
        RegCloseKey(key);
    }
    si->n_cpus = 1;
    si->cpus[0].cpu = 1;
    si->cpus[0].cores = (int32_t)sys.dwNumberOfProcessors;
    copy_str(si->cpus[0].model, sizeof(si->cpus[0].model), model);
}

static void win_net(oih_sysinfo_t *si)
{
    ULONG size = 0;
    MIB_IFTABLE *table;
    DWORD i;

    if (GetIfTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return;
    }
    table = (MIB_IFTABLE *)malloc(size);
    if (!table) {
        return;
    }
    if (GetIfTable(table, &size, FALSE) == NO_ERROR) {
        si->n_ios = 1;
        copy_str(si->ios[0].name, sizeof(si->ios[0].name), "all");
        for (i = 0; i < table->dwNumEntries; i++) {
            const MIB_IFROW *row = &table->table[i];
            si->ios[0].bytes_recv += row->dwInOctets;
            si->ios[0].bytes_sent += row->dwOutOctets;
            si->ios[0].packets_recv += (uint64_t)row->dwInUcastPkts + row->dwInNUcastPkts;
            si->ios[0].packets_sent += (uint64_t)row->dwOutUcastPkts + row->dwOutNUcastPkts;
        }
    }
    free(table);
}

static void win_disks(oih_sysinfo_t *si)
{
    char drives[512];
    DWORD n = GetLogicalDriveStringsA(sizeof(drives) - 1, drives);
    const char *p;

    if (n == 0 || n >= sizeof(drives)) {
        return;
    }
    for (p = drives; *p && si->n_disks < OIH_SYS_MAX_DISKS; p += strlen(p) + 1) {
        ULARGE_INTEGER avail, total, freeb;
        int i;
        if (GetDriveTypeA(p) != DRIVE_FIXED) {
            continue;
        }
        if (!GetDiskFreeSpaceExA(p, &avail, &total, &freeb) || total.QuadPart == 0) {
            continue;
        }
        i = si->n_disks++;
        copy_str(si->disks[i].mount, sizeof(si->disks[i].mount), p);
        si->disks[i].total = (uint64_t)total.QuadPart;
        si->disks[i].free = (uint64_t)avail.QuadPart;
        si->disks[i].used = (uint64_t)(total.QuadPart - freeb.QuadPart);
        si->disks[i].used_percent = 100.0 * (double)si->disks[i].used / (double)si->disks[i].total;
    }
}

int oih_pal_sysinfo(oih_sysinfo_t *si)
{
    memset(si, 0, sizeof(*si));
    win_host(si);
    win_mem(si);
    win_cpus(si);
    win_net(si);
    win_disks(si);
    return OIH_OK;
}
