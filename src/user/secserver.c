// SPDX-License-Identifier: BSD-2-Clause
//
// secserver：监听 TCP 8443，完成 PSK 握手后用 SM4-GCM 记录层回显。
// 用法（xv6 shell 支持后台运行）：secserver &   然后运行 secclient
// 可选：secserver -k <64位十六进制PSK>
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "libsec/sec.h"
#include "sec_user.h"

#define SEC_PORT 8443

static char buf[SEC_MAX_PLAIN + 1];
static char reply[SEC_MAX_PLAIN + 16];

int
main(int argc, char **argv)
{
  uchar psk[SEC_PSK_LEN], rnd[SEC_RANDOM_LEN];
  struct sec_io io;
  struct sec_chan ch;
  int ls, fd, i, n, r, plen, use_psk = 0, intl_suite = 0, use_kex = 0;

  for (i = 0; i < SEC_PSK_LEN; i++)
    psk[i] = sec_demo_psk()[i];
  for (i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-p") == 0) {
      use_psk = 1;
      continue;
    }
    if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
      const char *a = argv[++i];
      if (strcmp(a, "kex") == 0) {
        use_kex = 1;
        continue;
      } else if (strcmp(a, "aes") == 0)
        intl_suite = SEC_SUITE_PSK_AES128_GCM_SHA256;
      else if (strcmp(a, "chacha") == 0)
        intl_suite = SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256;
      else {
        printf("secserver: bad -a (aes|chacha)\n");
        exit(1);
      }
      use_psk = 1;
      continue;
    }
    if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
      use_psk = 1;
      if (sec_parse_psk(argv[++i], psk) < 0) {
        printf("secserver: bad PSK (need 64 hex chars)\n");
        exit(1);
      }
    }
  }

  ls = socket(2, 1, 0);
  if (ls < 0) {
    printf("secserver: socket failed\n");
    exit(1);
  }
  if (bind(ls, SEC_PORT) < 0) {
    printf("secserver: bind failed\n");
    close(ls);
    exit(1);
  }
  if (listen(ls) < 0) {
    printf("secserver: listen failed\n");
    close(ls);
    exit(1);
  }
  printf("secserver: listening on port %d\n", SEC_PORT);

  fd = accept(ls);
  if (fd < 0) {
    printf("secserver: accept failed\n");
    close(ls);
    exit(1);
  }
  sec_io_from_fd(&io, fd);

  if (sec_urandom(rnd, sizeof(rnd)) < 0) {
    printf("secserver: urandom failed\n");
    close(fd);
    close(ls);
    exit(1);
  }
  if (use_kex) {
    uchar spriv[SEC_SM2_PRIV_LEN], spub[SEC_SM2_PUB_LEN];
    uchar cpriv[SEC_SM2_PRIV_LEN], cpub[SEC_SM2_PUB_LEN];
    sec_demo_sm2_identity(1, spriv, spub);
    sec_demo_sm2_identity(0, cpriv, cpub);
    r = sec_handshake_server_sm2kex(&ch, &io, spriv, cpub, rnd);
    memset(spriv, 0, sizeof(spriv));
    memset(cpriv, 0, sizeof(cpriv));
  } else if (intl_suite) {
    r = sec_handshake_server_intl(&ch, &io, psk, rnd, intl_suite);
  } else if (use_psk) {
    r = sec_handshake_server(&ch, &io, psk, rnd);
  } else {
    uchar spriv[SEC_SM2_PRIV_LEN], spub[SEC_SM2_PUB_LEN];
    uchar cpriv[SEC_SM2_PRIV_LEN], cpub[SEC_SM2_PUB_LEN];
    sec_demo_sm2_identity(1, spriv, spub);
    sec_demo_sm2_identity(0, cpriv, cpub);
    r = sec_handshake_server_sm2(&ch, &io, spriv, cpub, rnd);
    memset(spriv, 0, sizeof(spriv));
    memset(cpriv, 0, sizeof(cpriv));
  }
  if (r != SEC_OK) {
    printf("secserver: handshake failed (%d)\n", r);
    close(fd);
    close(ls);
    exit(1);
  }
  if (use_kex)
    printf("secserver: handshake ok (SM2-KEX, SM4-GCM/SM3)\n");
  else if (intl_suite == SEC_SUITE_PSK_AES128_GCM_SHA256)
    printf("secserver: handshake ok (PSK, AES-128-GCM/SHA256)\n");
  else if (intl_suite == SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256)
    printf("secserver: handshake ok (PSK, ChaCha20-Poly1305/SHA256)\n");
  else if (use_psk)
    printf("secserver: handshake ok (PSK, SM4-GCM/SM3)\n");
  else
    printf("secserver: handshake ok (SM2-ECDHE, SM4-GCM/SM3)\n");

  n = sec_recv(&ch, &io, (uchar *)buf, sizeof(buf) - 1);
  if (n <= 0) {
    printf("secserver: recv failed (%d)\n", n);
    sec_destroy(&ch);
    close(fd);
    close(ls);
    exit(1);
  }
  buf[n] = 0;
  printf("secserver: got %d bytes: %s\n", n, buf);

  // 回复 "pong: <收到内容>"
  plen = 0;
  reply[plen++] = 'p';
  reply[plen++] = 'o';
  reply[plen++] = 'n';
  reply[plen++] = 'g';
  reply[plen++] = ':';
  reply[plen++] = ' ';
  for (i = 0; i < n; i++)
    reply[plen++] = buf[i];
  r = sec_send(&ch, &io, (const uchar *)reply, (uint)plen);
  if (r != SEC_OK)
    printf("secserver: send failed (%d)\n", r);
  r = sec_close(&ch, &io);
  if (r != SEC_OK)
    printf("secserver: close_notify failed (%d)\n", r);

  sec_destroy(&ch);
  close(fd);
  close(ls);
  exit(0);
}
