// SPDX-License-Identifier: BSD-2-Clause
//
// SM3 密码杂凑算法（GB/T 32905-2016），外加 HMAC-SM3 与 HKDF-SM3。
#include "sec_internal.h"

static inline uint32
rotl32(uint32 x, uint n)
{
  n &= 31;
  if (n == 0)
    return x;
  return (x << n) | (x >> (32 - n));
}

static inline uint32
sm3_p0(uint32 x)
{
  return x ^ rotl32(x, 9) ^ rotl32(x, 17);
}

static inline uint32
sm3_p1(uint32 x)
{
  return x ^ rotl32(x, 15) ^ rotl32(x, 23);
}

static void
sm3_compress(uint32 h[8], const uchar block[64])
{
  uint32 w[68], w1[64];
  uint32 a, b, c, d, e, f, g, hh;
  uint32 ss1, ss2, tt1, tt2, t;
  int j;

  for (j = 0; j < 16; j++)
    w[j] = sec_get_be32(block + 4 * j);
  for (j = 16; j < 68; j++)
    w[j] = sm3_p1(w[j - 16] ^ w[j - 9] ^ rotl32(w[j - 3], 15)) ^
           rotl32(w[j - 13], 7) ^ w[j - 6];
  for (j = 0; j < 64; j++)
    w1[j] = w[j] ^ w[j + 4];

  a = h[0];
  b = h[1];
  c = h[2];
  d = h[3];
  e = h[4];
  f = h[5];
  g = h[6];
  hh = h[7];

  for (j = 0; j < 64; j++) {
    t = (j < 16) ? 0x79cc4519U : 0x7a879d8aU;
    ss1 = rotl32(rotl32(a, 12) + e + rotl32(t, (uint)j % 32), 7);
    ss2 = ss1 ^ rotl32(a, 12);
    if (j < 16) {
      tt1 = (a ^ b ^ c) + d + ss2 + w1[j];
      tt2 = (e ^ f ^ g) + hh + ss1 + w[j];
    } else {
      tt1 = ((a & b) | (a & c) | (b & c)) + d + ss2 + w1[j];
      tt2 = ((e & f) | ((~e) & g)) + hh + ss1 + w[j];
    }
    d = c;
    c = rotl32(b, 9);
    b = a;
    a = tt1;
    hh = g;
    g = rotl32(f, 19);
    f = e;
    e = sm3_p0(tt2);
  }

  h[0] ^= a;
  h[1] ^= b;
  h[2] ^= c;
  h[3] ^= d;
  h[4] ^= e;
  h[5] ^= f;
  h[6] ^= g;
  h[7] ^= hh;

  sec_zero(w, sizeof(w));
  sec_zero(w1, sizeof(w1));
}

void
sm3_init(struct sm3_ctx *c)
{
  static const uint32 iv[8] = {
    0x7380166fU, 0x4914b2b9U, 0x172442d7U, 0xda8a0600U,
    0xa96f30bcU, 0x163138aaU, 0xe38dee4dU, 0xb0fb0e4eU,
  };
  int i;

  for (i = 0; i < 8; i++)
    c->h[i] = iv[i];
  c->total = 0;
  c->buf_len = 0;
}

void
sm3_update(struct sm3_ctx *c, const uchar *data, uint len)
{
  uint take;

  while (len > 0) {
    take = 64 - c->buf_len;
    if (take > len)
      take = len;
    sec_copy(c->buf + c->buf_len, data, take);
    c->buf_len += take;
    c->total += take;
    data += take;
    len -= take;
    if (c->buf_len == 64) {
      sm3_compress(c->h, c->buf);
      c->buf_len = 0;
    }
  }
}

void
sm3_final(struct sm3_ctx *c, uchar out[SEC_SM3_LEN])
{
  uchar pad[128];
  uint padlen;
  uint64 bits;
  int i;

  bits = c->total << 3;
  sec_zero(pad, sizeof(pad));
  pad[0] = 0x80;
  padlen = 1;
  while ((c->buf_len + padlen) % 64 != 56)
    padlen++;
  sec_put_be64(pad + padlen, bits);
  padlen += 8;
  sm3_update(c, pad, padlen);

  for (i = 0; i < 8; i++)
    sec_put_be32(out + 4 * i, c->h[i]);
  sec_zero(c, sizeof(*c));
  sec_zero(pad, sizeof(pad));
}

void
sm3_hash(const uchar *data, uint len, uchar out[SEC_SM3_LEN])
{
  struct sm3_ctx c;

  sm3_init(&c);
  sm3_update(&c, data, len);
  sm3_final(&c, out);
}

// ---------------- HMAC-SM3 ----------------

void
hmac_sm3_init(struct hmac_sm3_ctx *c, const uchar *key, uint klen)
{
  uchar k[64], ipad[64];
  int i;

  sec_zero(k, sizeof(k));
  if (klen > 64) {
    sm3_hash(key, klen, k);
  } else if (klen > 0) {
    sec_copy(k, key, klen);
  }
  for (i = 0; i < 64; i++) {
    ipad[i] = (uchar)(k[i] ^ 0x36);
    c->opad[i] = (uchar)(k[i] ^ 0x5c);
  }
  sm3_init(&c->inner);
  sm3_update(&c->inner, ipad, 64);
  sec_zero(k, sizeof(k));
  sec_zero(ipad, sizeof(ipad));
}

void
hmac_sm3_update(struct hmac_sm3_ctx *c, const uchar *data, uint len)
{
  sm3_update(&c->inner, data, len);
}

void
hmac_sm3_final(struct hmac_sm3_ctx *c, uchar out[SEC_SM3_LEN])
{
  uchar inner[SEC_SM3_LEN];
  struct sm3_ctx outer;

  sm3_final(&c->inner, inner);
  sm3_init(&outer);
  sm3_update(&outer, c->opad, 64);
  sm3_update(&outer, inner, SEC_SM3_LEN);
  sm3_final(&outer, out);
  sec_zero(inner, sizeof(inner));
  sec_zero(c->opad, sizeof(c->opad));
}

void
hmac_sm3(const uchar *key, uint klen, const uchar *data, uint dlen,
         uchar out[SEC_SM3_LEN])
{
  struct hmac_sm3_ctx c;

  hmac_sm3_init(&c, key, klen);
  hmac_sm3_update(&c, data, dlen);
  hmac_sm3_final(&c, out);
}

// ---------------- HKDF-SM3 ----------------

void
hkdf_sm3_extract(const uchar *salt, uint slen, const uchar *ikm, uint ilen,
                 uchar out[SEC_SM3_LEN])
{
  hmac_sm3(salt, slen, ikm, ilen, out);
}

void
hkdf_sm3_expand(const uchar *prk, uint prklen, const uchar *info, uint ilen,
                uchar *out, uint olen)
{
  uchar t[SEC_SM3_LEN], cbyte;
  uint tlen = 0, pos = 0, done, i = 0;
  struct hmac_sm3_ctx hc;

  if (olen > 255 * SEC_SM3_LEN)
    return;
  while (pos < olen) {
    hmac_sm3_init(&hc, prk, prklen);
    if (tlen > 0)
      hmac_sm3_update(&hc, t, tlen);
    if (ilen > 0)
      hmac_sm3_update(&hc, info, ilen);
    cbyte = (uchar)(++i);
    hmac_sm3_update(&hc, &cbyte, 1);
    hmac_sm3_final(&hc, t);
    tlen = SEC_SM3_LEN;
    done = olen - pos;
    if (done > tlen)
      done = tlen;
    sec_copy(out + pos, t, done);
    pos += done;
  }
  sec_zero(t, sizeof(t));
}
