// SPDX-License-Identifier: BSD-2-Clause
//
// xv6 用户态辅助：FD 回调、/dev/urandom 读取、十六进制 PSK 解析、演示 PSK。
#ifndef XV6_SEC_USER_H
#define XV6_SEC_USER_H

#include "libsec/sec.h"

void sec_io_from_fd(struct sec_io *io, int fd);
int sec_urandom(uchar *buf, uint len);
int sec_parse_psk(const char *s, uchar psk[SEC_PSK_LEN]);
const uchar *sec_demo_psk(void);
void sec_demo_sm2_identity(int is_server, uchar priv[SEC_SM2_PRIV_LEN],
                           uchar pub[SEC_SM2_PUB_LEN]);

#endif
