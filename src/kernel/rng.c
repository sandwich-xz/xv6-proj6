// SPDX-License-Identifier: BSD-2-Clause
//
// 内核 CSPRNG：ChaCha20 DRBG，每次请求后重键。
// 种子来源：内核时钟/节拍/CPU 号/栈地址等启动期噪声，经 SplitMix64 混合。
// 在 QEMU 中熵源有限（尤其无 virtio-rng 时），定位为演示级 CSPRNG；
// 生产环境应接入 virtio-rng 或硬件 RNG 再补种。
#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"

static struct spinlock rng_lock;
static int rng_ready;
static uchar rng_key[32];
static uint32 rng_ctr;
static uchar rng_buf[64];
static uint rng_off = 64;

int virtio_rng_read(uchar *out, uint len);

static uint32
rng_rotl(uint32 x, int n)
{
  return (x << n) | (x >> (32 - n));
}

#define QR(a, b, c, d)            \
  do {                            \
    (a) += (b);                   \
    (d) ^= (a);                   \
    (d) = rng_rotl((d), 16);      \
    (c) += (d);                   \
    (b) ^= (c);                   \
    (b) = rng_rotl((b), 12);      \
    (a) += (b);                   \
    (d) ^= (a);                   \
    (d) = rng_rotl((d), 8);       \
    (c) += (d);                   \
    (b) ^= (c);                   \
    (b) = rng_rotl((b), 7);       \
  } while (0)

static void
chacha_block(const uchar key[32], uint32 counter, uchar out[64])
{
  uint32 st[16], x[16], t;
  int i;

  st[0] = 0x61707865U;
  st[1] = 0x3320646eU;
  st[2] = 0x79622d32U;
  st[3] = 0x6b206574U;
  for (i = 0; i < 8; i++)
    st[4 + i] = (uint32)key[4 * i] | ((uint32)key[4 * i + 1] << 8) |
                ((uint32)key[4 * i + 2] << 16) |
                ((uint32)key[4 * i + 3] << 24);
  st[12] = counter;
  st[13] = 0x9e3779b9U;
  st[14] = 0x243f6a88U;
  st[15] = 0xb7e15162U;

  for (i = 0; i < 16; i++)
    x[i] = st[i];
  for (i = 0; i < 10; i++) {
    QR(x[0], x[4], x[8], x[12]);
    QR(x[1], x[5], x[9], x[13]);
    QR(x[2], x[6], x[10], x[14]);
    QR(x[3], x[7], x[11], x[15]);
    QR(x[0], x[5], x[10], x[15]);
    QR(x[1], x[6], x[11], x[12]);
    QR(x[2], x[7], x[8], x[13]);
    QR(x[3], x[4], x[9], x[14]);
  }
  for (i = 0; i < 16; i++) {
    t = st[i] + x[i];
    out[4 * i] = (uchar)(t & 0xff);
    out[4 * i + 1] = (uchar)((t >> 8) & 0xff);
    out[4 * i + 2] = (uchar)((t >> 16) & 0xff);
    out[4 * i + 3] = (uchar)((t >> 24) & 0xff);
  }
  for (i = 0; i < 16; i++) {
    st[i] = 0;
    x[i] = 0;
  }
  t = 0;
}

static uint64
rng_time(void)
{
#ifdef ARCH_RISCV
  return r_time();
#else
  uint64 v;

  asm volatile("rdtime.d %0, $r0" : "=r"(v));
  return v;
#endif
}

void
rng_init(void)
{
  uchar seed[64], block[64], hw[32];
  uint64 acc;
  int i, j, have_hw = 0;

  initlock(&rng_lock, "rng");
  for (i = 0; i < 8; i++) {
    acc = rng_time() ^ ((uint64)ticks << 32) ^ ((uint64)cpuid() << 56) ^
          (uint64)&seed;
    for (j = 0; j < 16; j++) {
      acc += rng_time() + 0x9e3779b97f4a7c15ULL;
      acc = (acc ^ (acc >> 30)) * 0xbf58476d1ce4e5b9ULL;
      acc = (acc ^ (acc >> 27)) * 0x94d049bb133111ebULL;
      acc ^= acc >> 31;
    }
    for (j = 0; j < 8; j++)
      seed[8 * i + j] = (uchar)(acc >> (8 * j));
  }
  // 可选硬件熵：QEMU 命令行加 virtio-rng 设备时混入 32 字节设备随机数；
  // 官方布局没有该设备时保持原启动期计时种子（演示级）。
  if (virtio_rng_read(hw, sizeof(hw)) == (int)sizeof(hw)) {
    for (i = 0; i < 32; i++)
      seed[i] ^= hw[i];
    have_hw = 1;
  }
  for (i = 0; i < 32; i++)
    hw[i] = 0;
  chacha_block(seed, 0, block);
  for (i = 0; i < 32; i++)
    rng_key[i] = (uchar)(block[i] ^ seed[32 + i]);
  rng_ctr = 0;
  rng_off = 64;
  for (i = 0; i < 64; i++) {
    seed[i] = 0;
    block[i] = 0;
  }
  rng_ready = 1;
  if (have_hw)
    printf("rng: seeded from virtio-rng\n");
}

void
rng_bytes(void *dst, int len)
{
  uchar *p = (uchar *)dst, tmp[64];
  int n, i;

  if (dst == 0 || len <= 0)
    return;
  if (!rng_ready) {
    for (i = 0; i < len; i++)
      p[i] = 0;
    return;
  }
  acquire(&rng_lock);
  while (len > 0) {
    if (rng_off >= 64) {
      chacha_block(rng_key, rng_ctr++, rng_buf);
      rng_off = 0;
    }
    n = 64 - (int)rng_off;
    if (n > len)
      n = len;
    for (i = 0; i < n; i++)
      p[i] = rng_buf[rng_off + i];
    rng_off += (uint)n;
    p += n;
    len -= n;
  }
  // 每次请求后重键：即使内部状态块泄露，旧输出不可逆推。
  chacha_block(rng_key, 0xffffffffU, tmp);
  for (i = 0; i < 32; i++)
    rng_key[i] = tmp[i];
  rng_ctr = 0;
  rng_off = 64;
  for (i = 0; i < 64; i++)
    tmp[i] = 0;
  release(&rng_lock);
}

uint32
rng_u32(void)
{
  uint32 v = 0;

  rng_bytes(&v, 4);
  return v;
}
