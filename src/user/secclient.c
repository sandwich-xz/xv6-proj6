// SPDX-License-Identifier: BSD-2-Clause
//
// secclient：通过 TCP 连接 secserver，完成 PSK 握手后用 SM4-GCM 记录层通信。
// 用法：secclient [-k <64位十六进制PSK>]
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "libsec/sec.h"
#include "sec_user.h"

#define LOCAL_IP 0x0a00020f // 10.0.2.15
#define SEC_PORT 8443

static char buf[SEC_MAX_PLAIN + 1];

int
main(int argc, char **argv)
{
  uchar psk[SEC_PSK_LEN], rnd[SEC_RANDOM_LEN];
  struct sec_io io;
  struct sec_chan ch;
  int fd, i, n, r, use_psk = 0, intl_suite = 0, use_kex = 0;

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
        printf("secclient: bad -a (aes|chacha)\n");
        exit(1);
      }
      use_psk = 1;
      continue;
    }
    if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
      use_psk = 1;
      if (sec_parse_psk(argv[++i], psk) < 0) {
        printf("secclient: bad PSK (need 64 hex chars)\n");
        exit(1);
      }
    }
  }

  fd = socket(2, 1, 0); // AF_INET, SOCK_STREAM
  if (fd < 0) {
    printf("secclient: socket failed\n");
    exit(1);
  }
  if (connect(fd, LOCAL_IP, SEC_PORT) < 0) {
    printf("secclient: connect failed\n");
    close(fd);
    exit(1);
  }
  sec_io_from_fd(&io, fd);

  if (sec_urandom(rnd, sizeof(rnd)) < 0) {
    printf("secclient: urandom failed\n");
    close(fd);
    exit(1);
  }
  if (use_kex) {
    uchar cpriv[SEC_SM2_PRIV_LEN], cpub[SEC_SM2_PUB_LEN];
    uchar spriv[SEC_SM2_PRIV_LEN], spub[SEC_SM2_PUB_LEN];
    sec_demo_sm2_identity(0, cpriv, cpub);
    sec_demo_sm2_identity(1, spriv, spub);
    r = sec_handshake_client_sm2kex(&ch, &io, cpriv, spub, rnd);
    memset(cpriv, 0, sizeof(cpriv));
    memset(spriv, 0, sizeof(spriv));
  } else if (intl_suite) {
    r = sec_handshake_client_intl(&ch, &io, psk, rnd, intl_suite);
  } else if (use_psk) {
    r = sec_handshake_client(&ch, &io, psk, rnd);
  } else {
    uchar cpriv[SEC_SM2_PRIV_LEN], cpub[SEC_SM2_PUB_LEN];
    uchar spriv[SEC_SM2_PRIV_LEN], spub[SEC_SM2_PUB_LEN];
    sec_demo_sm2_identity(0, cpriv, cpub);
    sec_demo_sm2_identity(1, spriv, spub);
    r = sec_handshake_client_sm2(&ch, &io, cpriv, spub, rnd);
    memset(cpriv, 0, sizeof(cpriv));
    memset(spriv, 0, sizeof(spriv));
  }
  if (r != SEC_OK) {
    printf("secclient: handshake failed (%d)\n", r);
    close(fd);
    exit(1);
  }
  if (use_kex)
    printf("secclient: handshake ok (SM2-KEX, SM4-GCM/SM3)\n");
  else if (intl_suite == SEC_SUITE_PSK_AES128_GCM_SHA256)
    printf("secclient: handshake ok (PSK, AES-128-GCM/SHA256)\n");
  else if (intl_suite == SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256)
    printf("secclient: handshake ok (PSK, ChaCha20-Poly1305/SHA256)\n");
  else if (use_psk)
    printf("secclient: handshake ok (PSK, SM4-GCM/SM3)\n");
  else
    printf("secclient: handshake ok (SM2-ECDHE, SM4-GCM/SM3)\n");

  {
    const char *msg = "hello from xv6 secclient";
    r = sec_send(&ch, &io, (const uchar *)msg, strlen(msg));
    if (r != SEC_OK) {
      printf("secclient: send failed (%d)\n", r);
      sec_destroy(&ch);
      close(fd);
      exit(1);
    }
  }

  n = sec_recv(&ch, &io, (uchar *)buf, sizeof(buf) - 1);
  if (n > 0) {
    buf[n] = 0;
    printf("secclient: got %d bytes: %s\n", n, buf);
  } else {
    printf("secclient: recv failed (%d)\n", n);
    sec_destroy(&ch);
    close(fd);
    exit(1);
  }

  n = sec_recv(&ch, &io, (uchar *)buf, sizeof(buf) - 1);
  if (n == 0)
    printf("secclient: close_notify ok\n");
  else
    printf("secclient: missing close_notify (%d)\n", n);

  sec_close(&ch, &io);
  sec_destroy(&ch);
  close(fd);
  exit(0);
}
