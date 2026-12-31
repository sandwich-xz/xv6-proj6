// SPDX-License-Identifier: BSD-2-Clause
//
// 内核安全 socket（socksec）自测：
//   [1] SM2 握手后用 socksec 装入密钥，内核 SM4-GCM 记录层自动加解密并回显；
//   [2] 客户端流量密钥被篡改时，服务端内核记录层解密认证失败（read < 0）。
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "libsec/sec.h"
#include "sec_user.h"

#define LOCAL_IP 0x0a00020f

struct socksec_params {
  uchar txkey[16];
  uchar rxkey[16];
  uchar txiv[4];
  uchar rxiv[4];
};

struct socksec_params2 {
  uint32 cipher; // 0=SM4-GCM, 1=AES-128-GCM, 2=ChaCha20-Poly1305
  uchar txkey[32];
  uchar rxkey[32];
  uchar txiv[4];
  uchar rxiv[4];
};

static char cbuf[256];
static char sbuf[256];
static char sreply[300];
static uchar cpriv[SEC_SM2_PRIV_LEN], cpub[SEC_SM2_PUB_LEN];
static uchar spriv[SEC_SM2_PRIV_LEN], spub[SEC_SM2_PUB_LEN];

static void
fill_params(struct sec_chan *ch, struct socksec_params *p)
{
  memmove(p->txkey, ch->tx.key, 16);
  memmove(p->rxkey, ch->rx.key, 16);
  memmove(p->txiv, ch->tx.iv, 4);
  memmove(p->rxiv, ch->rx.iv, 4);
}

static void
fill_params2(struct sec_chan *ch, struct socksec_params2 *p, uint32 cipher)
{
  p->cipher = cipher;
  memmove(p->txkey, ch->tx.key, 32);
  memmove(p->rxkey, ch->rx.key, 32);
  memmove(p->txiv, ch->tx.iv, 4);
  memmove(p->rxiv, ch->rx.iv, 4);
}

static int
run_pair(ushort port, int expect_ok, int corrupt_client_tx)
{
  int ls, fd, pid, status;
  uchar crnd[SEC_RANDOM_LEN], srnd[SEC_RANDOM_LEN];

  ls = socket(2, 1, 0);
  if (ls < 0)
    return -1;
  if (bind(ls, (int)port) < 0) {
    close(ls);
    return -1;
  }
  if (listen(ls) < 0) {
    close(ls);
    return -1;
  }

  pid = fork();
  if (pid == 0) {
    struct sec_io io;
    struct sec_chan ch;
    struct socksec_params p;
    const char *msg = "kernel-secure-hello";
    int c, r, n;

    c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, (int)port) < 0)
      exit(2);
    sec_io_from_fd(&io, c);
    if (sec_urandom(crnd, sizeof(crnd)) < 0)
      exit(3);
    sec_demo_sm2_identity(0, cpriv, cpub);
    sec_demo_sm2_identity(1, spriv, spub);
    r = sec_handshake_client_sm2(&ch, &io, cpriv, spub, crnd);
    if (r != SEC_OK)
      exit(4);
    fill_params(&ch, &p);
    if (corrupt_client_tx)
      p.txkey[0] ^= 0x01;
    if (socksec(c, &p, sizeof(p)) < 0)
      exit(5);
    if (write(c, msg, strlen(msg)) != (int)strlen(msg))
      exit(6);
    if (!expect_ok) {
      close(c);
      exit(0);
    }
    n = read(c, cbuf, sizeof(cbuf) - 1);
    if (n <= 0)
      exit(7);
    cbuf[n] = 0;
    if (strcmp(cbuf, "pong: kernel-secure-hello") != 0)
      exit(8);
    n = read(c, cbuf, sizeof(cbuf) - 1);
    if (n != 0)
      exit(9); // 服务端关闭时内核发送 close_notify，应读到 0
    close(c);
    exit(0);
  }

  fd = accept(ls);
  if (fd < 0) {
    close(ls);
    wait(&status);
    return -1;
  }
  {
    struct sec_io io;
    struct sec_chan ch;
    struct socksec_params p;
    int r, n;

    sec_io_from_fd(&io, fd);
    if (sec_urandom(srnd, sizeof(srnd)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sec_demo_sm2_identity(1, spriv, spub);
    sec_demo_sm2_identity(0, cpriv, cpub);
    r = sec_handshake_server_sm2(&ch, &io, spriv, cpub, srnd);
    if (r != SEC_OK) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    fill_params(&ch, &p);
    if (socksec(fd, &p, sizeof(p)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    n = read(fd, sbuf, sizeof(sbuf) - 1);
    if (!expect_ok) {
      close(fd);
      close(ls);
      wait(&status);
      return (n < 0 && status == 0) ? 0 : -1;
    }
    if (n <= 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sbuf[n] = 0;
    if (strcmp(sbuf, "kernel-secure-hello") != 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    memmove(sreply, "pong: ", 6);
    memmove(sreply + 6, sbuf, n);
    if (write(fd, sreply, 6 + n) != 6 + n) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    close(fd);
  }
  close(ls);
  wait(&status);
  return status == 0 ? 0 : -1;
}

static int
run_pair_intl(ushort port, int suite, uint32 cipher)
{
  int ls, fd, pid, status;
  uchar crnd[SEC_RANDOM_LEN], srnd[SEC_RANDOM_LEN];

  ls = socket(2, 1, 0);
  if (ls < 0)
    return -1;
  if (bind(ls, (int)port) < 0) {
    close(ls);
    return -1;
  }
  if (listen(ls) < 0) {
    close(ls);
    return -1;
  }
  pid = fork();
  if (pid == 0) {
    struct sec_io io;
    struct sec_chan ch;
    struct socksec_params2 p;
    const char *msg = "kernel-intl-secure";
    int c, r, n;

    c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, (int)port) < 0)
      exit(2);
    sec_io_from_fd(&io, c);
    if (sec_urandom(crnd, sizeof(crnd)) < 0)
      exit(3);
    r = sec_handshake_client_intl(&ch, &io, sec_demo_psk(), crnd, suite);
    if (r != SEC_OK)
      exit(4);
    fill_params2(&ch, &p, cipher);
    if (socksec(c, &p, sizeof(p)) < 0)
      exit(5);
    if (write(c, msg, strlen(msg)) != (int)strlen(msg))
      exit(6);
    n = read(c, cbuf, sizeof(cbuf) - 1);
    if (n <= 0)
      exit(7);
    cbuf[n] = 0;
    if (strcmp(cbuf, "pong: kernel-intl-secure") != 0)
      exit(8);
    n = read(c, cbuf, sizeof(cbuf) - 1);
    if (n != 0)
      exit(9);
    close(c);
    exit(0);
  }
  fd = accept(ls);
  if (fd < 0) {
    close(ls);
    wait(&status);
    return -1;
  }
  {
    struct sec_io io;
    struct sec_chan ch;
    struct socksec_params2 p;
    int r, n;

    sec_io_from_fd(&io, fd);
    if (sec_urandom(srnd, sizeof(srnd)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    r = sec_handshake_server_intl(&ch, &io, sec_demo_psk(), srnd, suite);
    if (r != SEC_OK) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    fill_params2(&ch, &p, cipher);
    if (socksec(fd, &p, sizeof(p)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    n = read(fd, sbuf, sizeof(sbuf) - 1);
    if (n <= 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sbuf[n] = 0;
    if (strcmp(sbuf, "kernel-intl-secure") != 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    memmove(sreply, "pong: ", 6);
    memmove(sreply + 6, sbuf, n);
    if (write(fd, sreply, 6 + n) != 6 + n) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    close(fd);
  }
  close(ls);
  wait(&status);
  return status == 0 ? 0 : -1;
}

int
main(void)
{
  int pass = 0, total = 0;

  total++;
  if (run_pair(9555, 1, 0) == 0) {
    printf("ksectest: [1] kernel socksec SM2-secure echo OK\n");
    pass++;
  } else {
    printf("ksectest: [1] FAIL kernel socksec echo\n");
  }

  total++;
  if (run_pair(9556, 0, 1) == 0) {
    printf("ksectest: [2] kernel socksec rejects wrong traffic key OK\n");
    pass++;
  } else {
    printf("ksectest: [2] FAIL kernel socksec auth\n");
  }

  total++;
  if (run_pair_intl(9557, SEC_SUITE_PSK_AES128_GCM_SHA256, 1) == 0) {
    printf("ksectest: [3] kernel socksec AES-128-GCM suite echo OK\n");
    pass++;
  } else {
    printf("ksectest: [3] FAIL kernel socksec AES suite\n");
  }

  total++;
  if (run_pair_intl(9558, SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256, 2) == 0) {
    printf("ksectest: [4] kernel socksec ChaCha20-Poly1305 suite echo OK\n");
    pass++;
  } else {
    printf("ksectest: [4] FAIL kernel socksec ChaCha suite\n");
  }

  printf("ksectest: %d/%d PASS\n", pass, total);
  exit(pass == total ? 0 : 1);
}
