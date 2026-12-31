// SPDX-License-Identifier: BSD-2-Clause
//
// ChaCha20（RFC 8439）、Poly1305（RFC 8439）与 ChaCha20-Poly1305 AEAD。
#include "sec_internal.h"

static inline uint32
rd_le32(const uchar *p)
{
  return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) |
         ((uint32)p[3] << 24);
}

static inline void
wr_le32(uchar *p, uint32 v)
{
  p[0] = (uchar)v;
  p[1] = (uchar)(v >> 8);
  p[2] = (uchar)(v >> 16);
  p[3] = (uchar)(v >> 24);
}

static inline uint32
chacha_rotl(uint32 x, int n)
{
  return (x << n) | (x >> (32 - n));
}

#define CHACHA_QR(a, b, c, d)          \
  do {                                 \
    (a) += (b); (d) ^= (a);            \
    (d) = chacha_rotl((d), 16);        \
    (c) += (d); (b) ^= (c);            \
    (b) = chacha_rotl((b), 12);        \
    (a) += (b); (d) ^= (a);            \
    (d) = chacha_rotl((d), 8);         \
    (c) += (d); (b) ^= (c);            \
    (b) = chacha_rotl((b), 7);         \
  } while (0)

static void
chacha20_block(const uchar key[32], uint32 counter, const uchar nonce[12],
               uchar out[64])
{
  uint32 st[16], x[16];
  int i;

  st[0] = 0x61707865U;
  st[1] = 0x3320646eU;
  st[2] = 0x79622d32U;
  st[3] = 0x6b206574U;
  for (i = 0; i < 8; i++)
    st[4 + i] = rd_le32(key + 4 * i);
  st[12] = counter;
  for (i = 0; i < 3; i++)
    st[13 + i] = rd_le32(nonce + 4 * i);
  for (i = 0; i < 16; i++)
    x[i] = st[i];
  for (i = 0; i < 10; i++) {
    CHACHA_QR(x[0], x[4], x[8], x[12]);
    CHACHA_QR(x[1], x[5], x[9], x[13]);
    CHACHA_QR(x[2], x[6], x[10], x[14]);
    CHACHA_QR(x[3], x[7], x[11], x[15]);
    CHACHA_QR(x[0], x[5], x[10], x[15]);
    CHACHA_QR(x[1], x[6], x[11], x[12]);
    CHACHA_QR(x[2], x[7], x[8], x[13]);
    CHACHA_QR(x[3], x[4], x[9], x[14]);
  }
  for (i = 0; i < 16; i++)
    wr_le32(out + 4 * i, st[i] + x[i]);
  sec_zero(st, sizeof(st));
  sec_zero(x, sizeof(x));
}

static void
chacha20_xor(const uchar key[32], uint32 counter, const uchar nonce[12],
             const uchar *in, uint len, uchar *out)
{
  uchar block[64];
  uint off = 0, n, i;

  while (off < len) {
    chacha20_block(key, counter++, nonce, block);
    n = len - off;
    if (n > 64)
      n = 64;
    for (i = 0; i < n; i++)
      out[off + i] = (uchar)(in[off + i] ^ block[i]);
    off += n;
  }
  sec_zero(block, sizeof(block));
}

// ---------------- Poly1305 ----------------

struct poly1305_ctx {
  uint32 r[5];
  uint32 s[4];
  uint32 h[5];
  uchar buf[16];
  uint buflen;
};

static void
poly1305_block(struct poly1305_ctx *c, const uchar m[16], uint32 hibit)
{
  uint64 d0, d1, d2, d3, d4;
  uint32 c0, c1, c2, c3, c4;
  uint32 h0, h1, h2, h3, h4;
  uint32 s1, s2, s3, s4;
  uint32 carry;

  h0 = c->h[0]; h1 = c->h[1]; h2 = c->h[2]; h3 = c->h[3]; h4 = c->h[4];
  h0 += rd_le32(m + 0) & 0x3ffffff;
  h1 += (rd_le32(m + 3) >> 2) & 0x3ffffff;
  h2 += (rd_le32(m + 6) >> 4) & 0x3ffffff;
  h3 += (rd_le32(m + 9) >> 6) & 0x3ffffff;
  h4 += (rd_le32(m + 12) >> 8) | hibit;

  s1 = c->r[1] * 5;
  s2 = c->r[2] * 5;
  s3 = c->r[3] * 5;
  s4 = c->r[4] * 5;
  d0 = (uint64)h0 * c->r[0] + (uint64)h1 * s4 + (uint64)h2 * s3 +
       (uint64)h3 * s2 + (uint64)h4 * s1;
  d1 = (uint64)h0 * c->r[1] + (uint64)h1 * c->r[0] + (uint64)h2 * s4 +
       (uint64)h3 * s3 + (uint64)h4 * s2;
  d2 = (uint64)h0 * c->r[2] + (uint64)h1 * c->r[1] + (uint64)h2 * c->r[0] +
       (uint64)h3 * s4 + (uint64)h4 * s3;
  d3 = (uint64)h0 * c->r[3] + (uint64)h1 * c->r[2] + (uint64)h2 * c->r[1] +
       (uint64)h3 * c->r[0] + (uint64)h4 * s4;
  d4 = (uint64)h0 * c->r[4] + (uint64)h1 * c->r[3] + (uint64)h2 * c->r[2] +
       (uint64)h3 * c->r[1] + (uint64)h4 * c->r[0];

  carry = (uint32)(d0 >> 26);
  h0 = (uint32)d0 & 0x3ffffff;
  d1 += carry;
  carry = (uint32)(d1 >> 26);
  h1 = (uint32)d1 & 0x3ffffff;
  d2 += carry;
  carry = (uint32)(d2 >> 26);
  h2 = (uint32)d2 & 0x3ffffff;
  d3 += carry;
  carry = (uint32)(d3 >> 26);
  h3 = (uint32)d3 & 0x3ffffff;
  d4 += carry;
  carry = (uint32)(d4 >> 26);
  h4 = (uint32)d4 & 0x3ffffff;
  h0 += carry * 5;
  carry = h0 >> 26;
  h0 &= 0x3ffffff;
  h1 += carry;
  c0 = h0; c1 = h1; c2 = h2; c3 = h3; c4 = h4;
  c->h[0] = c0; c->h[1] = c1; c->h[2] = c2; c->h[3] = c3; c->h[4] = c4;
}

static void
poly1305_init(struct poly1305_ctx *c, const uchar key[32])
{
  uint32 t0, t1, t2, t3;

  c->r[0] = rd_le32(key + 0) & 0x3ffffff;
  c->r[1] = (rd_le32(key + 3) >> 2) & 0x3ffff03;
  c->r[2] = (rd_le32(key + 6) >> 4) & 0x3ffc0ff;
  c->r[3] = (rd_le32(key + 9) >> 6) & 0x3f03fff;
  c->r[4] = (rd_le32(key + 12) >> 8) & 0x00fffff;
  t0 = rd_le32(key + 16);
  t1 = rd_le32(key + 20);
  t2 = rd_le32(key + 24);
  t3 = rd_le32(key + 28);
  c->s[0] = t0; c->s[1] = t1; c->s[2] = t2; c->s[3] = t3;
  c->h[0] = 0; c->h[1] = 0; c->h[2] = 0; c->h[3] = 0; c->h[4] = 0;
  c->buflen = 0;
}

static void
poly1305_update(struct poly1305_ctx *c, const uchar *data, uint len)
{
  uint take;

  while (len > 0) {
    take = 16 - c->buflen;
    if (take > len)
      take = len;
    sec_copy(c->buf + c->buflen, data, take);
    c->buflen += take;
    data += take;
    len -= take;
    if (c->buflen == 16) {
      poly1305_block(c, c->buf, 1U << 24);
      c->buflen = 0;
    }
  }
}

static void
poly1305_final(struct poly1305_ctx *c, uchar mac[16])
{
  uint32 h0, h1, h2, h3, h4;
  uint32 g0, g1, g2, g3, g4;
  uint32 mask, carry;
  uint64 f;
  uchar block[16];

  if (c->buflen > 0) {
    sec_zero(block, sizeof(block));
    sec_copy(block, c->buf, c->buflen);
    block[c->buflen] = 1;
    poly1305_block(c, block, 0);
    sec_zero(block, sizeof(block));
  }
  h0 = c->h[0]; h1 = c->h[1]; h2 = c->h[2]; h3 = c->h[3]; h4 = c->h[4];

  // 最终进位链
  carry = h1 >> 26; h1 &= 0x3ffffff; h2 += carry;
  carry = h2 >> 26; h2 &= 0x3ffffff; h3 += carry;
  carry = h3 >> 26; h3 &= 0x3ffffff; h4 += carry;
  carry = h4 >> 26; h4 &= 0x3ffffff; h0 += carry * 5;
  carry = h0 >> 26; h0 &= 0x3ffffff; h1 += carry;

  // 计算 h + 5 并与 2^130 比较（即常量时间选择 h - (2^130 - 5)）
  g0 = h0 + 5; carry = g0 >> 26; g0 &= 0x3ffffff;
  g1 = h1 + carry; carry = g1 >> 26; g1 &= 0x3ffffff;
  g2 = h2 + carry; carry = g2 >> 26; g2 &= 0x3ffffff;
  g3 = h3 + carry; carry = g3 >> 26; g3 &= 0x3ffffff;
  g4 = h4 + carry - (1U << 26);

  mask = (g4 >> 31) ? 0U : 0xffffffffU;
  g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
  mask = ~mask;
  h0 = (h0 & mask) | g0;
  h1 = (h1 & mask) | g1;
  h2 = (h2 & mask) | g2;
  h3 = (h3 & mask) | g3;
  h4 = (h4 & mask) | g4;

  // 打包成 4×32 位并加 pad
  h0 = (h0 | (h1 << 26)) & 0xffffffffU;
  h1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffU;
  h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffU;
  h3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffU;

  f = (uint64)h0 + c->s[0];
  wr_le32(mac + 0, (uint32)f);
  f = (f >> 32) + h1 + c->s[1];
  wr_le32(mac + 4, (uint32)f);
  f = (f >> 32) + h2 + c->s[2];
  wr_le32(mac + 8, (uint32)f);
  f = (f >> 32) + h3 + c->s[3];
  wr_le32(mac + 12, (uint32)f);
  sec_zero(c, sizeof(*c));
}

// ---------------- ChaCha20-Poly1305 AEAD ----------------

static void
poly1305_pad16(struct poly1305_ctx *c, uint len)
{
  static const uchar zero[16] = { 0 };
  uint rem = len & 15;

  if (rem != 0)
    poly1305_update(c, zero, 16 - rem);
}

static void
chacha20_poly1305_tag(const uchar key[32], const uchar nonce[12],
                      const uchar *aad, uint alen, const uchar *ct,
                      uint ctlen, uchar tag[16])
{
  uchar block0[64], otk[32];
  struct poly1305_ctx pc;
  uchar lens[16];

  chacha20_block(key, 0, nonce, block0);
  sec_copy(otk, block0, 32);
  sec_zero(block0, sizeof(block0));

  poly1305_init(&pc, otk);
  if (alen > 0)
    poly1305_update(&pc, aad, alen);
  poly1305_pad16(&pc, alen);
  if (ctlen > 0)
    poly1305_update(&pc, ct, ctlen);
  poly1305_pad16(&pc, ctlen);
  {
    uint64 a = (uint64)alen;
    uint64 c = (uint64)ctlen;
    int i;
    for (i = 0; i < 8; i++) {
      lens[i] = (uchar)(a >> (8 * i));
      lens[8 + i] = (uchar)(c >> (8 * i));
    }
  }
  poly1305_update(&pc, lens, 16);
  poly1305_final(&pc, tag);
  sec_zero(otk, sizeof(otk));
}

int
chacha20_poly1305_encrypt(const uchar key[32], const uchar nonce[12],
                          const uchar *aad, uint alen, const uchar *pt,
                          uint ptlen, uchar *ct, uchar tag[16])
{
  uchar tag2[16];

  if (key == 0 || nonce == 0 || tag == 0 || (ptlen > 0 && (pt == 0 || ct == 0)))
    return -1;
  if (ptlen > 0)
    chacha20_xor(key, 1, nonce, pt, ptlen, ct);
  chacha20_poly1305_tag(key, nonce, aad, alen, ct, ptlen, tag2);
  sec_copy(tag, tag2, 16);
  sec_zero(tag2, sizeof(tag2));
  return 0;
}

int
chacha20_poly1305_decrypt(const uchar key[32], const uchar nonce[12],
                          const uchar *aad, uint alen, const uchar *ct,
                          uint ctlen, const uchar *tag, uchar *pt)
{
  uchar expected[16];

  if (key == 0 || nonce == 0 || tag == 0 || (ctlen > 0 && (ct == 0 || pt == 0)))
    return -1;
  chacha20_poly1305_tag(key, nonce, aad, alen, ct, ctlen, expected);
  if (sec_diff(expected, tag, 16)) {
    sec_zero(expected, sizeof(expected));
    return -1;
  }
  sec_zero(expected, sizeof(expected));
  if (ctlen > 0)
    chacha20_xor(key, 1, nonce, ct, ctlen, pt);
  return 0;
}
