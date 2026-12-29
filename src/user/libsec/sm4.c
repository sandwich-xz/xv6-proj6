// SPDX-License-Identifier: BSD-2-Clause
//
// SM4 分组密码（GB/T 32907-2016）与 SM4-GCM（96 位 nonce、128 位 tag）。
// GCM 的域乘法按 NIST SP 800-38D 的位串约定直接实现（x^128+x^7+x^2+x+1）。
#include "sec_internal.h"

static const uchar sm4_sbox[256] = {
  0xd6, 0x90, 0xe9, 0xfe, 0xcc, 0xe1, 0x3d, 0xb7, 0x16, 0xb6, 0x14, 0xc2, 0x28, 0xfb, 0x2c, 0x05,
  0x2b, 0x67, 0x9a, 0x76, 0x2a, 0xbe, 0x04, 0xc3, 0xaa, 0x44, 0x13, 0x26, 0x49, 0x86, 0x06, 0x99,
  0x9c, 0x42, 0x50, 0xf4, 0x91, 0xef, 0x98, 0x7a, 0x33, 0x54, 0x0b, 0x43, 0xed, 0xcf, 0xac, 0x62,
  0xe4, 0xb3, 0x1c, 0xa9, 0xc9, 0x08, 0xe8, 0x95, 0x80, 0xdf, 0x94, 0xfa, 0x75, 0x8f, 0x3f, 0xa6,
  0x47, 0x07, 0xa7, 0xfc, 0xf3, 0x73, 0x17, 0xba, 0x83, 0x59, 0x3c, 0x19, 0xe6, 0x85, 0x4f, 0xa8,
  0x68, 0x6b, 0x81, 0xb2, 0x71, 0x64, 0xda, 0x8b, 0xf8, 0xeb, 0x0f, 0x4b, 0x70, 0x56, 0x9d, 0x35,
  0x1e, 0x24, 0x0e, 0x5e, 0x63, 0x58, 0xd1, 0xa2, 0x25, 0x22, 0x7c, 0x3b, 0x01, 0x21, 0x78, 0x87,
  0xd4, 0x00, 0x46, 0x57, 0x9f, 0xd3, 0x27, 0x52, 0x4c, 0x36, 0x02, 0xe7, 0xa0, 0xc4, 0xc8, 0x9e,
  0xea, 0xbf, 0x8a, 0xd2, 0x40, 0xc7, 0x38, 0xb5, 0xa3, 0xf7, 0xf2, 0xce, 0xf9, 0x61, 0x15, 0xa1,
  0xe0, 0xae, 0x5d, 0xa4, 0x9b, 0x34, 0x1a, 0x55, 0xad, 0x93, 0x32, 0x30, 0xf5, 0x8c, 0xb1, 0xe3,
  0x1d, 0xf6, 0xe2, 0x2e, 0x82, 0x66, 0xca, 0x60, 0xc0, 0x29, 0x23, 0xab, 0x0d, 0x53, 0x4e, 0x6f,
  0xd5, 0xdb, 0x37, 0x45, 0xde, 0xfd, 0x8e, 0x2f, 0x03, 0xff, 0x6a, 0x72, 0x6d, 0x6c, 0x5b, 0x51,
  0x8d, 0x1b, 0xaf, 0x92, 0xbb, 0xdd, 0xbc, 0x7f, 0x11, 0xd9, 0x5c, 0x41, 0x1f, 0x10, 0x5a, 0xd8,
  0x0a, 0xc1, 0x31, 0x88, 0xa5, 0xcd, 0x7b, 0xbd, 0x2d, 0x74, 0xd0, 0x12, 0xb8, 0xe5, 0xb4, 0xb0,
  0x89, 0x69, 0x97, 0x4a, 0x0c, 0x96, 0x77, 0x7e, 0x65, 0xb9, 0xf1, 0x09, 0xc5, 0x6e, 0xc6, 0x84,
  0x18, 0xf0, 0x7d, 0xec, 0x3a, 0xdc, 0x4d, 0x20, 0x79, 0xee, 0x5f, 0x3e, 0xd7, 0xcb, 0x39, 0x48,
};

static const uint32 sm4_fk[4] = {
  0xa3b1bac6U, 0x56aa3350U, 0x677d9197U, 0xb27022dcU,
};

static inline uint32
rotl32(uint32 x, uint n)
{
  n &= 31;
  if (n == 0)
    return x;
  return (x << n) | (x >> (32 - n));
}

static uint32
sm4_tau(uint32 a)
{
  return ((uint32)sm4_sbox[(a >> 24) & 0xff] << 24) |
         ((uint32)sm4_sbox[(a >> 16) & 0xff] << 16) |
         ((uint32)sm4_sbox[(a >> 8) & 0xff] << 8) |
         (uint32)sm4_sbox[a & 0xff];
}

static uint32
sm4_l(uint32 b)
{
  return b ^ rotl32(b, 2) ^ rotl32(b, 10) ^ rotl32(b, 18) ^ rotl32(b, 24);
}

static uint32
sm4_lp(uint32 b)
{
  return b ^ rotl32(b, 13) ^ rotl32(b, 23);
}

void
sm4_setkey_enc(struct sm4_ctx *c, const uchar key[16])
{
  uint32 k[36], mk[4], ck;
  int i, j;

  for (i = 0; i < 4; i++)
    mk[i] = sec_get_be32(key + 4 * i);
  for (i = 0; i < 4; i++)
    k[i] = mk[i] ^ sm4_fk[i];
  for (i = 0; i < 32; i++) {
    ck = 0;
    for (j = 0; j < 4; j++)
      ck = (ck << 8) | (uint32)((((4 * i + j) * 7)) & 0xff);
    k[i + 4] = k[i] ^ sm4_lp(sm4_tau(k[i + 1] ^ k[i + 2] ^ k[i + 3] ^ ck));
    c->rk[i] = k[i + 4];
  }
  sec_zero(k, sizeof(k));
  sec_zero(mk, sizeof(mk));
}

void
sm4_setkey_dec(struct sm4_ctx *c, const uchar key[16])
{
  struct sm4_ctx e;
  int i;

  sm4_setkey_enc(&e, key);
  for (i = 0; i < 32; i++)
    c->rk[i] = e.rk[31 - i];
  sec_zero(&e, sizeof(e));
}

static void
sm4_crypt(const struct sm4_ctx *c, const uchar in[16], uchar out[16])
{
  uint32 x[36];
  int i;

  for (i = 0; i < 4; i++)
    x[i] = sec_get_be32(in + 4 * i);
  for (i = 0; i < 32; i++)
    x[i + 4] = x[i] ^ sm4_l(sm4_tau(x[i + 1] ^ x[i + 2] ^ x[i + 3] ^ c->rk[i]));
  for (i = 0; i < 4; i++)
    sec_put_be32(out + 4 * i, x[35 - i]);
  sec_zero(x, sizeof(x));
}

void
sm4_encrypt_block(const struct sm4_ctx *c, const uchar in[16], uchar out[16])
{
  sm4_crypt(c, in, out);
}

void
sm4_decrypt_block(const struct sm4_ctx *c, const uchar in[16], uchar out[16])
{
  sm4_crypt(c, in, out);
}

// ---------------- GCM ----------------

// 128 位域乘法：Z = X * Y，多项式 x^128 + x^7 + x^2 + x + 1。
// 位序按 GCM 规范：X 的“第 0 位”是首字节最高位；R = 0xe1 || 0^120。
static void
gf_mul(uchar out[16], const uchar x[16], const uchar y[16])
{
  uchar z[16], v[16];
  int i, j;
  uchar lsb;

  sec_zero(z, sizeof(z));
  sec_copy(v, y, 16);
  for (i = 0; i < 128; i++) {
    if ((x[i / 8] >> (7 - (i % 8))) & 1)
      for (j = 0; j < 16; j++)
        z[j] ^= v[j];
    lsb = (uchar)(v[15] & 1);
    for (j = 15; j > 0; j--)
      v[j] = (uchar)((v[j] >> 1) | (v[j - 1] << 7));
    v[0] = (uchar)(v[0] >> 1);
    if (lsb)
      v[0] ^= 0xe1;
  }
  sec_copy(out, z, 16);
  sec_zero(z, sizeof(z));
  sec_zero(v, sizeof(v));
}

static void
ghash_update(uchar y[16], const uchar h[16], const uchar *data, uint len)
{
  uchar block[16];
  uint off = 0, n;
  int j;

  while (off < len) {
    n = len - off;
    if (n > 16)
      n = 16;
    sec_zero(block, sizeof(block));
    sec_copy(block, data + off, n);
    for (j = 0; j < 16; j++)
      y[j] ^= block[j];
    gf_mul(y, y, h);
    off += n;
  }
}

static void
inc32(uchar ctr[16])
{
  int i;

  for (i = 15; i >= 12; i--) {
    ctr[i] = (uchar)(ctr[i] + 1);
    if (ctr[i] != 0)
      break;
  }
}

static void
gcm_j0(const uchar nonce[SEC_GCM_NONCE_LEN], uchar j0[16])
{
  sec_copy(j0, nonce, SEC_GCM_NONCE_LEN);
  j0[12] = 0;
  j0[13] = 0;
  j0[14] = 0;
  j0[15] = 1;
}

// 计算 tag = GHASH(H, A, C) ^ E_K(J0)；ct 可与 pt 相同，但解密时用不到此函数。
static void
gcm_tag(const uchar *key, const uchar *nonce, const uchar *aad, uint alen,
        const uchar *ct, uint ctlen, uchar tag[SEC_GCM_TAG_LEN])
{
  struct sm4_ctx c;
  uchar h[16], j0[16], y[16], e[16], lenblk[16];
  uchar zero[16];
  int i;

  sec_zero(zero, sizeof(zero));
  sm4_setkey_enc(&c, key);
  sm4_encrypt_block(&c, zero, h);
  gcm_j0(nonce, j0);

  sec_zero(y, sizeof(y));
  ghash_update(y, h, aad, alen);
  ghash_update(y, h, ct, ctlen);

  sec_put_be64(lenblk, (uint64)alen * 8);
  sec_put_be64(lenblk + 8, (uint64)ctlen * 8);
  for (i = 0; i < 16; i++)
    y[i] ^= lenblk[i];
  gf_mul(y, y, h);

  sm4_encrypt_block(&c, j0, e);
  for (i = 0; i < 16; i++)
    tag[i] = (uchar)(y[i] ^ e[i]);

  sec_zero(&c, sizeof(c));
  sec_zero(h, sizeof(h));
  sec_zero(e, sizeof(e));
  sec_zero(y, sizeof(y));
}

static void
gcm_ctr_crypt(const uchar *key, const uchar *nonce, const uchar *in, uint len,
              uchar *out)
{
  struct sm4_ctx c;
  uchar ctr[16], stream[16];
  uint off = 0, n, i;

  sm4_setkey_enc(&c, key);
  gcm_j0(nonce, ctr);
  while (off < len) {
    inc32(ctr);
    sm4_encrypt_block(&c, ctr, stream);
    n = len - off;
    if (n > 16)
      n = 16;
    for (i = 0; i < n; i++)
      out[off + i] = (uchar)(in[off + i] ^ stream[i]);
    off += n;
  }
  sec_zero(&c, sizeof(c));
  sec_zero(ctr, sizeof(ctr));
  sec_zero(stream, sizeof(stream));
}

int
sm4_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                uint alen, const uchar *pt, uint ptlen, uchar *ct, uchar *tag)
{
  if (key == 0 || nonce == 0 || tag == 0 || (ptlen > 0 && (pt == 0 || ct == 0)))
    return -1;
  gcm_ctr_crypt(key, nonce, pt, ptlen, ct);
  gcm_tag(key, nonce, aad, alen, ct, ptlen, tag);
  return 0;
}

int
sm4_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                uchar *pt)
{
  uchar expected[SEC_GCM_TAG_LEN];

  if (key == 0 || nonce == 0 || tag == 0 || (ctlen > 0 && (ct == 0 || pt == 0)))
    return -1;
  gcm_tag(key, nonce, aad, alen, ct, ctlen, expected);
  if (sec_diff(expected, tag, SEC_GCM_TAG_LEN)) {
    sec_zero(expected, sizeof(expected));
    return -1;
  }
  sec_zero(expected, sizeof(expected));
  gcm_ctr_crypt(key, nonce, ct, ctlen, pt);
  return 0;
}
