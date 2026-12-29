// SPDX-License-Identifier: BSD-2-Clause
//
// xv6 用户态安全通道辅助函数。
#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"
#include "libsec/sec.h"
#include "sec_user.h"

static int
fd_read_cb(void *ctx, uchar *buf, uint len)
{
  int fd = (int)(uint64)ctx;
  int n = read(fd, buf, (int)len);

  if (n < 0)
    return -1;
  return n;
}

static int
fd_write_cb(void *ctx, uchar *buf, uint len)
{
  int fd = (int)(uint64)ctx;
  uint off = 0;
  int n;

  while (off < len) {
    n = write(fd, buf + off, (int)(len - off));
    if (n <= 0)
      return -1;
    off += (uint)n;
  }
  return (int)len;
}

void
sec_io_from_fd(struct sec_io *io, int fd)
{
  io->ctx = (void *)(uint64)fd;
  io->read = fd_read_cb;
  io->write = fd_write_cb;
}

int
sec_urandom(uchar *buf, uint len)
{
  int fd, n;
  uint off = 0;

  fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0)
    return -1;
  while (off < len) {
    n = read(fd, buf + off, (int)(len - off));
    if (n <= 0) {
      close(fd);
      return -1;
    }
    off += (uint)n;
  }
  close(fd);
  return 0;
}

int
sec_parse_psk(const char *s, uchar psk[SEC_PSK_LEN])
{
  int i, hi, lo, c;

  if (strlen(s) != SEC_PSK_LEN * 2)
    return -1;
  for (i = 0; i < SEC_PSK_LEN; i++) {
    c = s[2 * i];
    if (c >= '0' && c <= '9')
      hi = c - '0';
    else if (c >= 'a' && c <= 'f')
      hi = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      hi = c - 'A' + 10;
    else
      return -1;
    c = s[2 * i + 1];
    if (c >= '0' && c <= '9')
      lo = c - '0';
    else if (c >= 'a' && c <= 'f')
      lo = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      lo = c - 'A' + 10;
    else
      return -1;
    psk[i] = (uchar)((hi << 4) | lo);
  }
  return 0;
}

// 演示用预共享密钥（32 字节 ASCII）。仅用于本地演示，真实部署请用 -k 传入独立密钥。
const uchar *
sec_demo_psk(void)
{
  static const uchar psk[SEC_PSK_LEN] = {
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
  };
  return psk;
}
