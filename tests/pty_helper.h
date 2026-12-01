/*
 * 伪终端小工具（仅 POSIX）：用一对 pty 充当"串口设备"，测试 ConnectSerialPort。
 */
#ifndef OIH_TEST_PTY_HELPER_H
#define OIH_TEST_PTY_HELPER_H

#include <stddef.h>

/* 打开一对伪终端：返回主端描述符（失败 -1），slave_name 写入从端设备路径。 */
int pty_open_pair(char *slave_name, size_t cap);
/* 从主端读，最多等 timeout_ms；返回读到的字节数，超时返回 0，出错返回 -1。 */
int pty_read(int master, void *buf, size_t len, int timeout_ms);
int pty_write(int master, const void *buf, size_t len);
void pty_close(int master);

#endif /* OIH_TEST_PTY_HELPER_H */
