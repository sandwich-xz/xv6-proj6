// SPDX-License-Identifier: BSD-2-Clause
//
// SHA-256（FIPS 180-4）、HMAC-SHA256（RFC 2104）、HKDF-SHA256（RFC 5869）。
#include "sec_internal.h"

static const uint32 sha256_k[64] = {
  0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
  0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
  0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
  0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
  0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
  0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
  0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
  0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
  0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
  0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
  0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
  0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
  0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
  0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
  0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
  0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static inline uint32
rotr32(uint32 x, uint n)
{
  return (x >> n) | (x << (32 - n));
}

static void
sha256_compress(uint32 h[8], const uchar block[64])
{
  uint32 w[64], a, b, c, d, e, f, g, hh;
  int i;

  for (i = 0; i < 16; i++)
    w[i] = sec_get_be32(block + 4 * i);
  for (i = 16; i < 64; i++) {
    uint32 s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32 s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  a = h[0]; b = h[1]; c = h[2]; d = h[3];
  e = h[4]; f = h[5]; g = h[6]; hh = h[7];
  for (i = 0; i < 64; i++) {
    uint32 S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    uint32 ch = (e & f) ^ ((~e) & g);
    uint32 t = sha256_k[i] + w[i] + hh + S1 + ch;
    uint32 S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    uint32 maj = (a & b) ^ (a & c) ^ (b & c);
    hh = g; g = f; f = e; e = d + t;
    d = c; c = b; b = a; a = t + S0 + maj;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d;
  h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void
sha256_init(struct sha256_ctx *c)
{
  static const uint32 iv[8] = {
    0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
  };
  int i;

  for (i = 0; i < 8; i++)
    c->h[i] = iv[i];
  c->total = 0;
  c->buf_len = 0;
}

void
sha256_update(struct sha256_ctx *c, const uchar *data, uint len)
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
      sha256_compress(c->h, c->buf);
      c->buf_len = 0;
    }
  }
}

void
sha256_final(struct sha256_ctx *c, uchar out[SEC_SHA256_LEN])
{
  uchar pad[128];
  uint padlen = 1;
  uint64 bits = c->total << 3;
  int i;

  sec_zero(pad, sizeof(pad));
  pad[0] = 0x80;
  while ((c->buf_len + padlen) % 64 != 56)
    padlen++;
  sec_put_be64(pad + padlen, bits);
  padlen += 8;
  sha256_update(c, pad, padlen);
  for (i = 0; i < 8; i++)
    sec_put_be32(out + 4 * i, c->h[i]);
  sec_zero(c, sizeof(*c));
  sec_zero(pad, sizeof(pad));
}

void
sha256_hash(const uchar *data, uint len, uchar out[SEC_SHA256_LEN])
{
  struct sha256_ctx c;

  sha256_init(&c);
  sha256_update(&c, data, len);
  sha256_final(&c, out);
}

// ---------------- HMAC-SHA256 ----------------

void
hmac_sha256_init(struct hmac_sha256_ctx *c, const uchar *key, uint klen)
{
  uchar k[64], ipad[64];
  int i;

  sec_zero(k, sizeof(k));
  if (klen > 64)
    sha256_hash(key, klen, k);
  else if (klen > 0)
    sec_copy(k, key, klen);
  for (i = 0; i < 64; i++) {
    ipad[i] = (uchar)(k[i] ^ 0x36);
    c->opad[i] = (uchar)(k[i] ^ 0x5c);
  }
  sha256_init(&c->inner);
  sha256_update(&c->inner, ipad, 64);
  sec_zero(k, sizeof(k));
  sec_zero(ipad, sizeof(ipad));
}

void
hmac_sha256_update(struct hmac_sha256_ctx *c, const uchar *data, uint len)
{
  sha256_update(&c->inner, data, len);
}

void
hmac_sha256_final(struct hmac_sha256_ctx *c, uchar out[SEC_SHA256_LEN])
{
  uchar inner[SEC_SHA256_LEN];
  struct sha256_ctx outer;

  sha256_final(&c->inner, inner);
  sha256_init(&outer);
  sha256_update(&outer, c->opad, 64);
  sha256_update(&outer, inner, SEC_SHA256_LEN);
  sha256_final(&outer, out);
  sec_zero(inner, sizeof(inner));
  sec_zero(c->opad, sizeof(c->opad));
}

void
hmac_sha256(const uchar *key, uint klen, const uchar *data, uint dlen,
            uchar out[SEC_SHA256_LEN])
{
  struct hmac_sha256_ctx c;

  hmac_sha256_init(&c, key, klen);
  hmac_sha256_update(&c, data, dlen);
  hmac_sha256_final(&c, out);
}

void
hkdf_sha256_extract(const uchar *salt, uint slen, const uchar *ikm, uint ilen,
                    uchar out[SEC_SHA256_LEN])
{
  hmac_sha256(salt, slen, ikm, ilen, out);
}

void
hkdf_sha256_expand(const uchar *prk, uint prklen, const uchar *info, uint ilen,
                   uchar *out, uint olen)
{
  uchar t[SEC_SHA256_LEN], cbyte;
  uint tlen = 0, pos = 0, done, i = 0;
  struct hmac_sha256_ctx hc;

  if (olen > 255 * SEC_SHA256_LEN)
    return;
  while (pos < olen) {
    hmac_sha256_init(&hc, prk, prklen);
    if (tlen > 0)
      hmac_sha256_update(&hc, t, tlen);
    if (ilen > 0)
      hmac_sha256_update(&hc, info, ilen);
    cbyte = (uchar)(++i);
    hmac_sha256_update(&hc, &cbyte, 1);
    hmac_sha256_final(&hc, t);
    tlen = SEC_SHA256_LEN;
    done = olen - pos;
    if (done > tlen)
      done = tlen;
    sec_copy(out + pos, t, done);
    pos += done;
  }
  sec_zero(t, sizeof(t));
}
