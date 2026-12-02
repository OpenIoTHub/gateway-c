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
 * 状态：已做 MinGW（x86_64 / i686）交叉编译验证，未在 Windows 真机 / 真实串口上运行验证。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 /* CancelIoEx */
#endif

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
