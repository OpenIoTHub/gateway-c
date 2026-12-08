/*
 * 串口（Win32 通信 API）：ConnectSerialPort 的 Windows 实现。
 *
 * 参数含义对齐 jacobsa/go-serial 的 OpenOptions（gateway-go 在 Windows 上使用的实现，open_windows.go）：
 *   - 端口名不以 '\' 开头时自动加上 "\\.\" 前缀（COM10 及以上必须如此）；
 *   - DCB：二进制模式、DTR 置位；数据位 / 停止位 / 校验 / RTS-CTS 流控按选项设置
 *     （未启用流控时 RTS 保持未置位，与 go-serial 一致）；
 *   - 读写语义与 POSIX 版（serial_posix.c）一致：首字节按调用者给的超时等待，之后按
 *     InterCharacterTimeout 等待，凑够 MinimumReadSize 或字符间超时后返回；
 *   - RS485 相关选项未实现（go-serial 在 Windows 上同样不支持）。
 *
 * 数据泵是一读一写两个线程：同步句柄上的读写会被系统串行化（读阻塞时写也发不出去），
 * 所以用重叠 I/O（FILE_FLAG_OVERLAPPED），读与写各用一个事件；等待按分片进行，
 * 以便 oih_serial_shutdown 能唤醒阻塞者。
 *
 * 串口列表（serialList）用 SetupAPI 枚举 Ports 与 Modem 两个设备安装类，端口名取设备注册表里的 PortName，
 * VID / PID / 序列号从设备实例 ID 解析，产品名取总线报告的设备描述。
 *
 * 状态：已做 MinGW（x86_64 / i686）交叉编译验证，未在 Windows 真机 / 真实串口上运行验证。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 /* CancelIoEx、SetupDiGetDevicePropertyW */
#endif

#include <windows.h>

#include <setupapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "oih/oih_pal.h"

#define SERIAL_SLICE_MS 200 /* 阻塞中的读写最迟这么久能发现端口已被 shutdown */

struct oih_serial {
    HANDLE h;
    HANDLE rev; /* 读用的事件（手动复位） */
    HANDLE wev; /* 写用的事件 */
    volatile LONG closed;
    uint32_t min_read;
    uint32_t inter_char_ms;
};

static int serial_is_closed(oih_serial_t *s)
{
    return InterlockedCompareExchange(&s->closed, 0, 0) != 0;
}

static void set_err(char *err, size_t cap, const char *what, const char *name)
{
    if (err && cap > 0) {
        DWORD code = GetLastError();
        switch (code) {
        case ERROR_FILE_NOT_FOUND: snprintf(err, cap, "%s %.100s: port not found", what, name); break;
        case ERROR_ACCESS_DENIED: snprintf(err, cap, "%s %.100s: access denied (port in use?)", what, name); break;
        default: snprintf(err, cap, "%s %.100s: windows error %lu", what, name, (unsigned long)code); break;
        }
    }
}

oih_serial_t *oih_serial_open(const oih_serial_opts_t *o, char *err, size_t errcap)
{
    char path[300];
    COMMTIMEOUTS to;
    oih_serial_t *s;
    HANDLE h;
    DCB dcb;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!o->port_name || !o->port_name[0]) {
        if (err) {
            snprintf(err, errcap, "empty port name");
        }
        return NULL;
    }
    if (o->baud_rate == 0) {
        if (err) {
            snprintf(err, errcap, "unsupported baud rate 0");
        }
        return NULL;
    }
    snprintf(path, sizeof(path), "%s%.256s", o->port_name[0] == '\\' ? "" : "\\\\.\\", o->port_name);
    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        set_err(err, errcap, "open", o->port_name);
        return NULL;
    }

    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.BaudRate = o->baud_rate;
    dcb.ByteSize = (BYTE)((o->data_bits >= 5 && o->data_bits <= 8) ? o->data_bits : 8);
    dcb.StopBits = o->stop_bits == 2 ? TWOSTOPBITS : ONESTOPBIT;
    if (o->parity == 1) {
        dcb.fParity = TRUE;
        dcb.Parity = ODDPARITY;
    } else if (o->parity == 2) {
        dcb.fParity = TRUE;
        dcb.Parity = EVENPARITY;
    } else {
        dcb.Parity = NOPARITY;
    }
    if (o->rtscts) {
        dcb.fOutxCtsFlow = TRUE;
        dcb.fRtsControl = RTS_CONTROL_HANDSHAKE;
    }
    /* 读超时：缓冲里有数据就立即返回；没有数据则一直等到第一个字节到达。
     * 真正的超时与取消由 serial_read_some 用事件等待 + CancelIoEx 实现。 */
    memset(&to, 0, sizeof(to));
    to.ReadIntervalTimeout = MAXDWORD;
    to.ReadTotalTimeoutMultiplier = MAXDWORD;
    to.ReadTotalTimeoutConstant = MAXDWORD - 1;
    if (!SetCommState(h, &dcb) || !SetupComm(h, 4096, 4096) || !SetCommTimeouts(h, &to)) {
        set_err(err, errcap, "configure", o->port_name);
        CloseHandle(h);
        return NULL;
    }

    s = (oih_serial_t *)calloc(1, sizeof(*s));
    if (s) {
        s->rev = CreateEventA(NULL, TRUE, FALSE, NULL);
        s->wev = CreateEventA(NULL, TRUE, FALSE, NULL);
    }
    if (!s || !s->rev || !s->wev) {
        if (s) {
            if (s->rev) {
                CloseHandle(s->rev);
            }
            if (s->wev) {
                CloseHandle(s->wev);
            }
            free(s);
        }
        CloseHandle(h);
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    s->h = h;
    s->min_read = o->min_read_size;
    s->inter_char_ms = o->inter_char_timeout_ms;
    return s;
}

/* 等一个重叠操作完成。超时或端口被关闭时取消它；即便被取消，也可能已经传输了一部分数据。
 * 返回 OIH_OK（*n 为传输的字节数）/ OIH_TIMEOUT / OIH_ERR。 */
static int wait_overlapped(oih_serial_t *s, OVERLAPPED *ov, int timeout_ms, DWORD *n)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    int result = OIH_OK;

    for (;;) {
        DWORD slice = SERIAL_SLICE_MS, wr;
        if (serial_is_closed(s)) {
            result = OIH_ERR;
            break;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                result = OIH_TIMEOUT;
                break;
            }
            if (deadline - now < slice) {
                slice = (DWORD)(deadline - now);
            }
        }
        wr = WaitForSingleObject(ov->hEvent, slice);
        if (wr == WAIT_OBJECT_0) {
            return GetOverlappedResult(s->h, ov, n, FALSE) ? OIH_OK : OIH_ERR;
        }
        if (wr != WAIT_TIMEOUT) {
            result = OIH_ERR;
            break;
        }
    }
    /* 取消并等它收尾（OVERLAPPED 在栈上，必须确认内核不再使用它） */
    CancelIoEx(s->h, ov);
    if (GetOverlappedResult(s->h, ov, n, TRUE) && *n > 0) {
        return OIH_OK; /* 取消之前已经完成了一部分 */
    }
    *n = 0;
    return result;
}

/* 读至少 1 个字节（最多 len）。返回字节数 / OIH_TIMEOUT / OIH_ERR。 */
static int serial_read_some(oih_serial_t *s, uint8_t *buf, size_t len, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;

    for (;;) {
        OVERLAPPED ov;
        DWORD n = 0;
        int left = -1, rc;

        if (serial_is_closed(s)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            left = now >= deadline ? 0 : (int)(deadline - now);
        }
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = s->rev;
        ResetEvent(s->rev);
        if (ReadFile(s->h, buf, len > 0x10000 ? 0x10000 : (DWORD)len, &n, &ov)) {
            rc = OIH_OK; /* 缓冲里已有数据：同步完成 */
        } else if (GetLastError() == ERROR_IO_PENDING) {
            rc = wait_overlapped(s, &ov, left, &n);
        } else {
            return OIH_ERR; /* 设备被拔出等 */
        }
        if (rc != OIH_OK) {
            return rc;
        }
        if (n > 0) {
            return (int)n;
        }
        /* 没有出错却一个字节也没读到（驱动的读超时先到了）：没到期限就接着等 */
        if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
            return OIH_TIMEOUT;
        }
        Sleep(1);
    }
}

int oih_serial_read(oih_serial_t *s, void *buf, size_t len, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    size_t want = s->min_read > 1 ? s->min_read : 1;

    if (want > len) {
        want = len;
    }
    while (got < want) {
        /* 首字节按调用者的超时等；之后按字符间超时等（未设置则一直等到凑够最小读取量） */
        int t = got == 0 ? timeout_ms : (s->inter_char_ms > 0 ? (int)s->inter_char_ms : -1);
        int rc = serial_read_some(s, p + got, len - got, t);
        if (rc == OIH_TIMEOUT && got > 0) {
            break;
        }
        if (rc <= 0) {
            return rc;
        }
        got += (size_t)rc;
    }
    return (int)got;
}

int oih_serial_write(oih_serial_t *s, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;

    while (sent < len) {
        OVERLAPPED ov;
        DWORD n = 0, chunk = len - sent > 0x10000 ? 0x10000 : (DWORD)(len - sent);

        if (serial_is_closed(s)) {
            return OIH_ERR;
        }
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = s->wev;
        ResetEvent(s->wev);
        if (!WriteFile(s->h, p + sent, chunk, &n, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING || wait_overlapped(s, &ov, -1, &n) != OIH_OK) {
                return OIH_ERR;
            }
        }
        if (n == 0) {
            return OIH_ERR;
        }
        sent += n;
    }
    return (int)len;
}

void oih_serial_shutdown(oih_serial_t *s)
{
    if (InterlockedExchange(&s->closed, 1) == 0) {
        CancelIoEx(s->h, NULL); /* 立即唤醒阻塞的读写；它们随后看到 closed 标志并退出 */
    }
}

void oih_serial_close(oih_serial_t *s)
{
    if (s) {
        CloseHandle(s->h);
        CloseHandle(s->rev);
        CloseHandle(s->wev);
        free(s);
    }
}

/* ---------------- 串口列表（PROTOCOL §6.7） ---------------- */

/* 设备安装类：Ports（COM 与 LPT），Modem（一部分 USB CDC 设备装在这一类下） */
static const GUID k_class_ports = { 0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
static const GUID k_class_modem = { 0x4d36e96d, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
/* DEVPKEY_Device_BusReportedDeviceDesc：USB 设备描述符里的产品名（SPDRP_DEVICEDESC 是驱动 INF 里的名字） */
static const DEVPROPKEY k_bus_reported_desc = {
    { 0x540b947e, 0x8b40, 0x45bc, { 0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2 } }, 4 };

#define LIST_WCHARS 512

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap)
{
    char tmp[LIST_WCHARS * 3];
    size_t len;

    out[0] = '\0';
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, tmp, (int)sizeof(tmp), NULL, NULL) <= 0) {
        return;
    }
    /* 截断切在多字节字符中间时由核心退到字符边界 */
    len = strlen(tmp);
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(out, tmp, len);
    out[len] = '\0';
}

/* 设备注册表属性（REG_SZ；REG_MULTI_SZ 取第一个）。取不到时为空串 */
static void reg_prop(HDEVINFO set, SP_DEVINFO_DATA *info, DWORD prop, wchar_t *out)
{
    memset(out, 0, LIST_WCHARS * sizeof(wchar_t));
    if (!SetupDiGetDeviceRegistryPropertyW(set, info, prop, NULL, (PBYTE)out, (LIST_WCHARS - 2) * sizeof(wchar_t),
                                           NULL)) {
        out[0] = 0;
    }
}

static bool is_hex(wchar_t c)
{
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
}

/* 在实例 ID 里找 key（"VID_" / "PID_"，大小写不限）后面的 4 位十六进制，返回其后的位置 */
static const wchar_t *find_hex4(const wchar_t *s, const wchar_t *key, char out[5])
{
    out[0] = '\0';
    for (; *s; s++) {
        int i;
        if (_wcsnicmp(s, key, 4) != 0) {
            continue;
        }
        for (i = 0; i < 4; i++) {
            if (!is_hex(s[4 + i])) {
                out[0] = '\0';
                return NULL;
            }
            out[i] = (char)towupper(s[4 + i]);
        }
        out[4] = '\0';
        return s + 8;
    }
    return NULL;
}

/* 实例 ID 里的序列号：
 *   USB\VID_10C4&PID_EA60\0001                 最后一段，不含 '&'（含 '&' 的是系统生成的）
 *   FTDIBUS\VID_0403+PID_6001+A50285BIA\0000   PID 之后 '+' 到下一个 '+' 或 '\' */
static void instance_serial(const wchar_t *id, const wchar_t *after_pid, char *out, size_t cap)
{
    wchar_t sn[LIST_WCHARS];
    size_t n = 0;

    out[0] = '\0';
    if (after_pid && *after_pid == L'+') {
        for (after_pid++; *after_pid && *after_pid != L'+' && *after_pid != L'\\' && n + 1 < LIST_WCHARS; after_pid++) {
            sn[n++] = *after_pid;
        }
    } else if (_wcsnicmp(id, L"USB\\", 4) == 0) {
        const wchar_t *last = wcsrchr(id, L'\\');
        if (last && !wcschr(last, L'&')) {
            for (last++; *last && n + 1 < LIST_WCHARS; last++) {
                sn[n++] = *last;
            }
        }
    }
    sn[n] = 0;
    wide_to_utf8(sn, out, cap);
}

static int list_class(const GUID *cls, oih_serial_port_fn fn, void *user)
{
    HDEVINFO set = SetupDiGetClassDevsW(cls, NULL, NULL, DIGCF_PRESENT);
    SP_DEVINFO_DATA info;
    DWORD i;
    int count = 0;

    if (set == INVALID_HANDLE_VALUE) {
        return OIH_ERR;
    }
    for (i = 0;; i++) {
        wchar_t name[LIST_WCHARS], id[LIST_WCHARS], text[LIST_WCHARS];
        const wchar_t *after_pid = NULL;
        oih_serial_port_t port;
        DEVPROPTYPE ptype = 0;
        DWORD size = sizeof(name) - sizeof(wchar_t), type = 0;
        HKEY key;

        memset(&info, 0, sizeof(info));
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(set, i, &info)) {
            break;
        }
        key = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) {
            continue;
        }
        memset(name, 0, sizeof(name));
        if (RegQueryValueExW(key, L"PortName", NULL, &type, (LPBYTE)name, &size) != ERROR_SUCCESS || type != REG_SZ) {
            name[0] = 0;
        }
        RegCloseKey(key);
        if (_wcsnicmp(name, L"COM", 3) != 0) {
            continue; /* LPT 口也在 Ports 类里 */
        }
        memset(&port, 0, sizeof(port));
        wide_to_utf8(name, port.name, sizeof(port.name));

        memset(id, 0, sizeof(id));
        if (SetupDiGetDeviceInstanceIdW(set, &info, id, LIST_WCHARS - 1, NULL)) {
            if (find_hex4(id, L"VID_", port.vid)) {
                after_pid = find_hex4(id, L"PID_", port.pid);
            }
            if (!port.pid[0]) {
                port.vid[0] = '\0';
            }
        }
        if (port.vid[0]) {
            instance_serial(id, after_pid, port.serial_number, sizeof(port.serial_number));
            memset(text, 0, sizeof(text));
            if (SetupDiGetDevicePropertyW(set, &info, &k_bus_reported_desc, &ptype, (PBYTE)text,
                                          sizeof(text) - sizeof(wchar_t), NULL, 0) &&
                ptype == DEVPROP_TYPE_STRING) {
                wide_to_utf8(text, port.description, sizeof(port.description));
            } else {
                reg_prop(set, &info, SPDRP_DEVICEDESC, text);
                wide_to_utf8(text, port.description, sizeof(port.description));
            }
            reg_prop(set, &info, SPDRP_MFG, text);
            wide_to_utf8(text, port.manufacturer, sizeof(port.manufacturer));
        }
        fn(&port, user);
        count++;
    }
    SetupDiDestroyDeviceInfoList(set);
    return count;
}

int oih_serial_list(oih_serial_port_fn fn, void *user)
{
    int ports = list_class(&k_class_ports, fn, user);
    int modems = list_class(&k_class_modem, fn, user);

    if (ports < 0 && modems < 0) {
        return OIH_ERR;
    }
    return (ports > 0 ? ports : 0) + (modems > 0 ? modems : 0);
}
