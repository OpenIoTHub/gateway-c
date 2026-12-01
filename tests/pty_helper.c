#if !defined(_WIN32)

#if !defined(_XOPEN_SOURCE) && !defined(__APPLE__)
#define _XOPEN_SOURCE 600 /* posix_openpt / grantpt / unlockpt / ptsname */
#endif

#include "pty_helper.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int pty_open_pair(char *slave_name, size_t cap)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    const char *name;

    if (master < 0) {
        return -1;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0 || (name = ptsname(master)) == NULL) {
        close(master);
        return -1;
    }
    snprintf(slave_name, cap, "%s", name);
    return master;
}

int pty_read(int master, void *buf, size_t len, int timeout_ms)
{
    struct pollfd pfd;
    ssize_t n;
    pfd.fd = master;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) <= 0) {
        return 0;
    }
    n = read(master, buf, len);
    return n < 0 ? -1 : (int)n;
}

int pty_write(int master, const void *buf, size_t len)
{
    ssize_t n = write(master, buf, len);
    return n < 0 ? -1 : (int)n;
}

void pty_close(int master)
{
    close(master);
}

#else

/* Windows 上没有伪终端测试；保留一个符号避免空翻译单元 */
int oih_pty_helper_unused;

#endif
