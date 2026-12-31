// SPDX-License-Identifier: BSD-2-Clause
//
// sectest：在本机 TCP 环回上自测安全通道：
//   [0] /dev/urandom 连续读取不同
//   [1] PSK 正例：握手、数据、close_notify
//   [2] PSK 错密钥：双方握手拒绝
//   [3] SM2 正例：静态身份签名 + 临时 ECDH 握手、数据、close_notify
//   [4] SM2 错服务端公钥：客户端验签失败，双方握手拒绝
//   [5] PSK + AES-128-GCM + SHA-256 套件
//   [6] PSK + ChaCha20-Poly1305 + SHA-256 套件
//   [7] GM/T 0003.3 SM2 双向密钥交换（SM2-KEX）套件
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "libsec/sec.h"
#include "sec_user.h"

#define LOCAL_IP 0x0a00020f // 10.0.2.15

// 原生 xv6 用户栈只有 4 KiB；大缓冲区放静态区，避免叠加库栈帧后溢出。
static char cbuf[SEC_MAX_PLAIN + 1];
static char sbuf[SEC_MAX_PLAIN + 1];
static char sreply[SEC_MAX_PLAIN + 16];
static uchar c_priv[SEC_SM2_PRIV_LEN], c_pub[SEC_SM2_PUB_LEN];
static uchar s_priv[SEC_SM2_PRIV_LEN], s_pub[SEC_SM2_PUB_LEN];

static int
run_pair(ushort port, const uchar *cpsk, const uchar *spsk, int expect_ok,
         int suite)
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
    // 子进程：客户端
    struct sec_io io;
    struct sec_chan ch;
    int c, r, n;
    const char *msg = "client says hi";

    c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, (int)port) < 0)
      exit(2);
    sec_io_from_fd(&io, c);
    if (sec_urandom(crnd, sizeof(crnd)) < 0)
      exit(3);
    if (suite)
      r = sec_handshake_client_intl(&ch, &io, cpsk, crnd, suite);
    else
      r = sec_handshake_client(&ch, &io, cpsk, crnd);
    if (!expect_ok) {
      // 预期握手失败：失败则本进程退出码 0
      sec_destroy(&ch);
      close(c);
      exit(r != SEC_OK ? 0 : 1);
    }
    if (r != SEC_OK)
      exit(4);
    if (sec_send(&ch, &io, (const uchar *)msg, strlen(msg)) != SEC_OK)
      exit(5);
    n = sec_recv(&ch, &io, (uchar *)cbuf, sizeof(cbuf) - 1);
    if (n <= 0)
      exit(6);
    cbuf[n] = 0;
    if (strcmp(cbuf, "pong: client says hi") != 0)
      exit(7);
    n = sec_recv(&ch, &io, (uchar *)cbuf, sizeof(cbuf) - 1);
    if (n != 0)
      exit(8);
    sec_close(&ch, &io);
    sec_destroy(&ch);
    close(c);
    exit(0);
  }

  // 父进程：服务端
  fd = accept(ls);
  if (fd < 0) {
    close(ls);
    wait(&status);
    return -1;
  }
  {
    struct sec_io io;
    struct sec_chan ch;
    int r, n, plen, i;

    sec_io_from_fd(&io, fd);
    if (sec_urandom(srnd, sizeof(srnd)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    if (suite)
      r = sec_handshake_server_intl(&ch, &io, spsk, srnd, suite);
    else
      r = sec_handshake_server(&ch, &io, spsk, srnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      // 服务端握手术必须失败，且客户端也按预期失败（退出码 0）
      return (r != SEC_OK && status == 0) ? 0 : -1;
    }
    if (r != SEC_OK) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    n = sec_recv(&ch, &io, (uchar *)sbuf, sizeof(sbuf) - 1);
    if (n <= 0) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sbuf[n] = 0;
    plen = 0;
    sreply[plen++] = 'p';
    sreply[plen++] = 'o';
    sreply[plen++] = 'n';
    sreply[plen++] = 'g';
    sreply[plen++] = ':';
    sreply[plen++] = ' ';
    for (i = 0; i < n; i++)
      sreply[plen++] = sbuf[i];
    r = sec_send(&ch, &io, (const uchar *)sreply, (uint)plen);
    if (r != SEC_OK) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sec_close(&ch, &io);
    sec_destroy(&ch);
  }
  close(fd);
  close(ls);
  wait(&status);
  return status == 0 ? 0 : -1;
}

static int
run_pair_sm2(ushort port, int expect_ok, int wrong_server_pub, int use_kex)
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
    const char *msg = "client says hi";
    const uchar *peer;
    int c, r, n;

    c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, (int)port) < 0)
      exit(2);
    sec_io_from_fd(&io, c);
    if (sec_urandom(crnd, sizeof(crnd)) < 0)
      exit(3);
    sec_demo_sm2_identity(0, c_priv, c_pub);
    sec_demo_sm2_identity(1, s_priv, s_pub);
    peer = wrong_server_pub ? c_pub : s_pub;
    if (use_kex)
      r = sec_handshake_client_sm2kex(&ch, &io, c_priv, peer, crnd);
    else
      r = sec_handshake_client_sm2(&ch, &io, c_priv, peer, crnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(c);
      exit(r != SEC_OK ? 0 : 1);
    }
    if (r != SEC_OK)
      exit(4);
    if (sec_send(&ch, &io, (const uchar *)msg, strlen(msg)) != SEC_OK)
      exit(5);
    n = sec_recv(&ch, &io, (uchar *)cbuf, sizeof(cbuf) - 1);
    if (n <= 0)
      exit(6);
    cbuf[n] = 0;
    if (strcmp(cbuf, "pong: client says hi") != 0)
      exit(7);
    n = sec_recv(&ch, &io, (uchar *)cbuf, sizeof(cbuf) - 1);
    if (n != 0)
      exit(8);
    sec_close(&ch, &io);
    sec_destroy(&ch);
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
    int r, n, plen, i;

    sec_io_from_fd(&io, fd);
    if (sec_urandom(srnd, sizeof(srnd)) < 0) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sec_demo_sm2_identity(1, s_priv, s_pub);
    sec_demo_sm2_identity(0, c_priv, c_pub);
    if (use_kex)
      r = sec_handshake_server_sm2kex(&ch, &io, s_priv, c_pub, srnd);
    else
      r = sec_handshake_server_sm2(&ch, &io, s_priv, c_pub, srnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      return (r != SEC_OK && status == 0) ? 0 : -1;
    }
    if (r != SEC_OK) {
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    n = sec_recv(&ch, &io, (uchar *)sbuf, sizeof(sbuf) - 1);
    if (n <= 0) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sbuf[n] = 0;
    plen = 0;
    sreply[plen++] = 'p';
    sreply[plen++] = 'o';
    sreply[plen++] = 'n';
    sreply[plen++] = 'g';
    sreply[plen++] = ':';
    sreply[plen++] = ' ';
    for (i = 0; i < n; i++)
      sreply[plen++] = sbuf[i];
    r = sec_send(&ch, &io, (const uchar *)sreply, (uint)plen);
    if (r != SEC_OK) {
      sec_destroy(&ch);
      close(fd);
      close(ls);
      wait(&status);
      return -1;
    }
    sec_close(&ch, &io);
    sec_destroy(&ch);
  }
  close(fd);
  close(ls);
  wait(&status);
  return status == 0 ? 0 : -1;
}

int
main(void)
{
  uchar badpsk[SEC_PSK_LEN];
  uchar r1[32], r2[32], z[32];
  int pass = 0, total = 0, i;

  total++;
  memset(z, 0, sizeof(z));
  if (sec_urandom(r1, sizeof(r1)) == 0 && sec_urandom(r2, sizeof(r2)) == 0 &&
      memcmp(r1, r2, sizeof(r1)) != 0 && memcmp(r1, z, sizeof(r1)) != 0) {
    printf("sectest: [0] /dev/urandom differs across reads OK\n");
    pass++;
  } else {
    printf("sectest: [0] FAIL urandom sanity\n");
  }

  total++;
  if (run_pair(9443, sec_demo_psk(), sec_demo_psk(), 1, 0) == 0) {
    printf("sectest: [1] PSK handshake/data/close_notify OK\n");
    pass++;
  } else {
    printf("sectest: [1] FAIL positive case\n");
  }

  for (i = 0; i < SEC_PSK_LEN; i++)
    badpsk[i] = (uchar)(sec_demo_psk()[i] ^ (i == 0 ? 0x01 : 0));
  total++;
  if (run_pair(9444, badpsk, sec_demo_psk(), 0, 0) == 0) {
    printf("sectest: [2] wrong PSK rejected by both sides OK\n");
    pass++;
  } else {
    printf("sectest: [2] FAIL wrong-PSK case\n");
  }

  total++;
  if (run_pair_sm2(9445, 1, 0, 0) == 0) {
    printf("sectest: [3] SM2-ECDHE handshake/data/close_notify OK\n");
    pass++;
  } else {
    printf("sectest: [3] FAIL SM2 positive case\n");
  }

  total++;
  if (run_pair_sm2(9446, 0, 1, 0) == 0) {
    printf("sectest: [4] SM2 wrong server pubkey rejected OK\n");
    pass++;
  } else {
    printf("sectest: [4] FAIL SM2 wrong-pubkey case\n");
  }

  total++;
  if (run_pair(9447, sec_demo_psk(), sec_demo_psk(), 1,
               SEC_SUITE_PSK_AES128_GCM_SHA256) == 0) {
    printf("sectest: [5] PSK+AES-128-GCM/SHA256 handshake/data/close_notify OK\n");
    pass++;
  } else {
    printf("sectest: [5] FAIL AES-128-GCM suite\n");
  }

  total++;
  if (run_pair(9448, sec_demo_psk(), sec_demo_psk(), 1,
               SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256) == 0) {
    printf("sectest: [6] PSK+ChaCha20-Poly1305/SHA256 handshake/data/close_notify OK\n");
    pass++;
  } else {
    printf("sectest: [6] FAIL ChaCha20-Poly1305 suite\n");
  }

  total++;
  if (run_pair_sm2(9449, 1, 0, 1) == 0) {
    printf("sectest: [7] SM2-KEX handshake/data/close_notify OK\n");
    pass++;
  } else {
    printf("sectest: [7] FAIL SM2-KEX suite\n");
  }

  printf("sectest: %d/%d PASS\n", pass, total);
  exit(pass == total ? 0 : 1);
}
