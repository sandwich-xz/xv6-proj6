// SPDX-License-Identifier: BSD-2-Clause
//
// AES-128（FIPS 197）与 AES-128-GCM（NIST SP 800-38D，96 位 nonce、128 位 tag）。
#include "sec_internal.h"

static const uchar aes_sbox[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
  0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
  0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
  0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
  0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
  0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
  0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
  0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
  0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static const uint32 aes_rcon[10] = {
  0x01000000U, 0x02000000U, 0x04000000U, 0x08000000U, 0x10000000U,
  0x20000000U, 0x40000000U, 0x80000000U, 0x1b000000U, 0x36000000U,
};

static inline uint32
aes_rotl(uint32 x, int n)
{
  return (x << n) | (x >> (32 - n));
}

void
aes128_setkey_enc(struct aes128_ctx *c, const uchar key[16])
{
  int i;
  uint32 temp;

  for (i = 0; i < 4; i++)
    c->rk[i] = sec_get_be32(key + 4 * i);
  for (i = 4; i < 44; i++) {
    temp = c->rk[i - 1];
    if ((i & 3) == 0) {
      temp = aes_rotl(temp, 8);
      temp = ((uint32)aes_sbox[(temp >> 24) & 0xff] << 24) |
             ((uint32)aes_sbox[(temp >> 16) & 0xff] << 16) |
             ((uint32)aes_sbox[(temp >> 8) & 0xff] << 8) |
             (uint32)aes_sbox[temp & 0xff];
      temp ^= aes_rcon[i / 4 - 1];
    }
    c->rk[i] = c->rk[i - 4] ^ temp;
  }
}

static void
aes_addroundkey(uchar s[16], const struct aes128_ctx *c, int round)
{
  int col, row;

  for (col = 0; col < 4; col++) {
    uint32 w = c->rk[round * 4 + col];
    for (row = 0; row < 4; row++)
      s[4 * col + row] ^= (uchar)(w >> (24 - 8 * row));
  }
}

static void
aes_subbytes(uchar s[16])
{
  int i;

  for (i = 0; i < 16; i++)
    s[i] = aes_sbox[s[i]];
}

static void
aes_shiftrows(uchar s[16])
{
  uchar t;

  // row 1 左移 1
  t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
  // row 2 左移 2
  t = s[2]; s[2] = s[10]; s[10] = t;
  t = s[6]; s[6] = s[14]; s[14] = t;
  // row 3 左移 3（右移 1）
  t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
}

static uchar
aes_xtime(uchar x)
{
  return (uchar)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

static void
aes_mixcolumns(uchar s[16])
{
  int c;
  for (c = 0; c < 4; c++) {
    uchar *p = s + 4 * c;
    uchar a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
    uchar t = a0 ^ a1 ^ a2 ^ a3;
    p[0] = a0 ^ t ^ aes_xtime(a0 ^ a1);
    p[1] = a1 ^ t ^ aes_xtime(a1 ^ a2);
    p[2] = a2 ^ t ^ aes_xtime(a2 ^ a3);
    p[3] = a3 ^ t ^ aes_xtime(a3 ^ a0);
  }
}

void
aes128_encrypt_block(const struct aes128_ctx *c, const uchar in[16],
                     uchar out[16])
{
  uchar s[16];
  int round;

  sec_copy(s, in, 16);
  aes_addroundkey(s, c, 0);
  for (round = 1; round <= 10; round++) {
    aes_subbytes(s);
    aes_shiftrows(s);
    if (round != 10)
      aes_mixcolumns(s);
    aes_addroundkey(s, c, round);
  }
  sec_copy(out, s, 16);
  sec_zero(s, sizeof(s));
}

// ---------------- AES-GCM ----------------
// GCM 的 GHASH/CTR 结构与 SM4-GCM 相同，分组加密换成 AES-128。

static void
aes_gf_mul(uchar out[16], const uchar x[16], const uchar y[16])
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
aes_ghash_update(uchar y[16], const uchar h[16], const uchar *data, uint len)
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
    aes_gf_mul(y, y, h);
    off += n;
  }
}

static void
aes_inc32(uchar ctr[16])
{
  int i;

  for (i = 15; i >= 12; i--) {
    ctr[i] = (uchar)(ctr[i] + 1);
    if (ctr[i] != 0)
      break;
  }
}

static void
aes_gcm_tag(const uchar *key, const uchar *nonce, const uchar *aad, uint alen,
            const uchar *ct, uint ctlen, uchar tag[16])
{
  struct aes128_ctx c;
  uchar h[16], j0[16], y[16], e[16], lenblk[16], zero[16];
  int i;

  sec_zero(zero, sizeof(zero));
  aes128_setkey_enc(&c, key);
  aes128_encrypt_block(&c, zero, h);
  sec_copy(j0, nonce, 12);
  j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;

  sec_zero(y, sizeof(y));
  aes_ghash_update(y, h, aad, alen);
  aes_ghash_update(y, h, ct, ctlen);
  sec_put_be64(lenblk, (uint64)alen * 8);
  sec_put_be64(lenblk + 8, (uint64)ctlen * 8);
  for (i = 0; i < 16; i++)
    y[i] ^= lenblk[i];
  aes_gf_mul(y, y, h);
  aes128_encrypt_block(&c, j0, e);
  for (i = 0; i < 16; i++)
    tag[i] = (uchar)(y[i] ^ e[i]);
  sec_zero(&c, sizeof(c));
  sec_zero(h, sizeof(h));
  sec_zero(e, sizeof(e));
  sec_zero(y, sizeof(y));
}

static void
aes_gcm_ctr_crypt(const uchar *key, const uchar *nonce, const uchar *in,
                  uint len, uchar *out)
{
  struct aes128_ctx c;
  uchar ctr[16], stream[16];
  uint off = 0, n, i;

  aes128_setkey_enc(&c, key);
  sec_copy(ctr, nonce, 12);
  ctr[12] = 0; ctr[13] = 0; ctr[14] = 0; ctr[15] = 1;
  while (off < len) {
    aes_inc32(ctr);
    aes128_encrypt_block(&c, ctr, stream);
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
aes128_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                   uint alen, const uchar *pt, uint ptlen, uchar *ct,
                   uchar *tag)
{
  if (key == 0 || nonce == 0 || tag == 0 || (ptlen > 0 && (pt == 0 || ct == 0)))
    return -1;
  aes_gcm_ctr_crypt(key, nonce, pt, ptlen, ct);
  aes_gcm_tag(key, nonce, aad, alen, ct, ptlen, tag);
  return 0;
}

int
aes128_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                   uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                   uchar *pt)
{
  uchar expected[16];

  if (key == 0 || nonce == 0 || tag == 0 || (ctlen > 0 && (ct == 0 || pt == 0)))
    return -1;
  aes_gcm_tag(key, nonce, aad, alen, ct, ctlen, expected);
  if (sec_diff(expected, tag, 16)) {
    sec_zero(expected, sizeof(expected));
    return -1;
  }
  sec_zero(expected, sizeof(expected));
  aes_gcm_ctr_crypt(key, nonce, ct, ctlen, pt);
  return 0;
}
