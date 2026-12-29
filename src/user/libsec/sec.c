// SPDX-License-Identifier: BSD-2-Clause
//
// libsec 记录层与 PSK 握手。
//
// 协议概要（M1，PSK + SM4-GCM + SM3）：
//   1. C -> S: ClientHello  { version, suite, client_random[32] }
//   2. S -> C: ServerHello  { version, suite, server_random[32], confirm_s[32] }
//   3. C -> S: ClientFinished { confirm_c[32] }
//
//   THS   = SM3(ClientHello || ServerHello 前缀[0..37])
//   PRK   = HKDF-Extract(salt = client_random || server_random, IKM = PSK)
//   OKM   = HKDF-Expand(PRK, info = "xv6-sec-v1" || THS, 104)
//   OKM   = c2s_key[16] || s2c_key[16] || c2s_iv[4] || s2c_iv[4]
//           || client_fin_key[32] || server_fin_key[32]
//   confirm_s = HMAC-SM3(server_fin_key, THS)
//   confirm_c = HMAC-SM3(client_fin_key, THS)
//
// 记录格式：type(1) | version(1) | len(2) | ciphertext[len] | tag[16]
//   nonce = iv(4) || seq(8, 大端)，AAD = 记录头 4 字节。
//   发送/接收序号各自从 0 严格递增；认证失败不推进接收序号。
#include "sec_internal.h"

#define OKM_LEN (16 + 16 + 4 + 4 + 32 + 32)

static int
io_write_all(struct sec_io *io, const uchar *buf, uint len)
{
  uint off = 0;
  int n;

  while (off < len) {
    n = io->write(io->ctx, (uchar *)(buf + off), len - off);
    if (n <= 0 || (uint)n > len - off)
      return SEC_ERR_IO;
    off += (uint)n;
  }
  return SEC_OK;
}

static int
io_read_all(struct sec_io *io, uchar *buf, uint len)
{
  uint off = 0;
  int n;

  while (off < len) {
    n = io->read(io->ctx, buf + off, len - off);
    if (n < 0 || (uint)n > len - off)
      return SEC_ERR_IO;
    if (n == 0)
      return off == 0 ? SEC_ERR_EOF : SEC_ERR_TRUNC;
    off += (uint)n;
  }
  return SEC_OK;
}

static int
hs_recv(struct sec_io *io, uchar *msg, uint maxlen, uint *msglen)
{
  uchar hdr[3];
  uint blen;
  int r;

  r = io_read_all(io, hdr, 3);
  if (r != SEC_OK)
    return r;
  blen = sec_get_be16(hdr + 1);
  if ((uint)3 + blen > maxlen)
    return SEC_ERR_FORMAT;
  sec_copy(msg, hdr, 3);
  r = io_read_all(io, msg + 3, blen);
  if (r != SEC_OK)
    return r;
  *msglen = 3 + blen;
  return SEC_OK;
}

static void
derive_okm(const uchar psk[SEC_PSK_LEN], const uchar cr[SEC_RANDOM_LEN],
           const uchar sr[SEC_RANDOM_LEN], const uchar ths[SEC_SM3_LEN],
           uchar okm[OKM_LEN])
{
  uchar salt[64], prk[SEC_SM3_LEN], info[10 + SEC_SM3_LEN];

  sec_copy(salt, cr, SEC_RANDOM_LEN);
  sec_copy(salt + SEC_RANDOM_LEN, sr, SEC_RANDOM_LEN);
  hkdf_sm3_extract(salt, sizeof(salt), psk, SEC_PSK_LEN, prk);
  sec_copy(info, "xv6-sec-v1", 10);
  sec_copy(info + 10, ths, SEC_SM3_LEN);
  hkdf_sm3_expand(prk, SEC_SM3_LEN, info, sizeof(info), okm, OKM_LEN);

  sec_zero(salt, sizeof(salt));
  sec_zero(prk, sizeof(prk));
  sec_zero(info, sizeof(info));
}

static void
install_keys(struct sec_chan *c, const uchar okm[OKM_LEN], int is_client)
{
  const uchar *c2s_key = okm;
  const uchar *s2c_key = okm + 16;
  const uchar *c2s_iv = okm + 32;
  const uchar *s2c_iv = okm + 36;

  sec_zero(c, sizeof(*c));
  if (is_client) {
    sec_copy(c->tx.key, c2s_key, 16);
    sec_copy(c->tx.iv, c2s_iv, 4);
    sec_copy(c->rx.key, s2c_key, 16);
    sec_copy(c->rx.iv, s2c_iv, 4);
  } else {
    sec_copy(c->tx.key, s2c_key, 16);
    sec_copy(c->tx.iv, s2c_iv, 4);
    sec_copy(c->rx.key, c2s_key, 16);
    sec_copy(c->rx.iv, c2s_iv, 4);
  }
  c->tx.seq = 0;
  c->rx.seq = 0;
  c->established = 1;
}

static uint
msg_type(const uchar *msg)
{
  return msg[0];
}

static void
build_transcript(const uchar *ch, const uchar *sh, uchar ths[SEC_SM3_LEN])
{
  struct sm3_ctx sc;

  // ServerHello 只取前缀：header(3) + version(1) + suite(2) + server_random(32)，
  // 不含 confirm_s；避免确认值自身进入转录哈希。
  sm3_init(&sc);
  sm3_update(&sc, ch, 38);
  sm3_update(&sc, sh, 38);
  sm3_final(&sc, ths);
}

int
sec_handshake_client(struct sec_chan *c, struct sec_io *io,
                     const uchar psk[SEC_PSK_LEN],
                     const uchar client_random[SEC_RANDOM_LEN])
{
  uchar ch[38], msg[128], ths[SEC_SM3_LEN], okm[OKM_LEN];
  uchar expect[SEC_SM3_LEN], confirm[SEC_SM3_LEN], cf[35];
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 || psk == 0 ||
      client_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  ch[0] = SEC_HS_CLIENT_HELLO;
  sec_put_be16(ch + 1, 35);
  ch[3] = SEC_PROTO_VERSION;
  sec_put_be16(ch + 4, SEC_SUITE_PSK_SM4_GCM_SM3);
  sec_copy(ch + 6, client_random, SEC_RANDOM_LEN);
  r = io_write_all(io, ch, sizeof(ch));
  if (r != SEC_OK)
    return r;

  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != 70 || msg_type(msg) != SEC_HS_SERVER_HELLO ||
      msg[3] != SEC_PROTO_VERSION ||
      sec_get_be16(msg + 4) != SEC_SUITE_PSK_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;

  build_transcript(ch, msg, ths);
  derive_okm(psk, client_random, msg + 6, ths, okm);

  // 验证服务端确认值
  hmac_sm3(okm + 72, 32, ths, SEC_SM3_LEN, expect);
  if (sec_diff(expect, msg + 38, SEC_SM3_LEN)) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return SEC_ERR_AUTH;
  }

  // 发送客户端确认值
  hmac_sm3(okm + 40, 32, ths, SEC_SM3_LEN, confirm);
  cf[0] = SEC_HS_CLIENT_FINISHED;
  sec_put_be16(cf + 1, 32);
  sec_copy(cf + 3, confirm, SEC_SM3_LEN);
  r = io_write_all(io, cf, sizeof(cf));
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return r;
  }

  install_keys(c, okm, 1);
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(expect, sizeof(expect));
  sec_zero(confirm, sizeof(confirm));
  sec_zero(ch, sizeof(ch));
  sec_zero(cf, sizeof(cf));
  return SEC_OK;
}

int
sec_handshake_server(struct sec_chan *c, struct sec_io *io,
                     const uchar psk[SEC_PSK_LEN],
                     const uchar server_random[SEC_RANDOM_LEN])
{
  uchar msg[128], ch[38], sh[70], ths[SEC_SM3_LEN], okm[OKM_LEN];
  uchar expect[SEC_SM3_LEN], crand[SEC_RANDOM_LEN];
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 || psk == 0 ||
      server_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != 38 || msg_type(msg) != SEC_HS_CLIENT_HELLO ||
      msg[3] != SEC_PROTO_VERSION ||
      sec_get_be16(msg + 4) != SEC_SUITE_PSK_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;
  sec_copy(ch, msg, sizeof(ch));
  sec_copy(crand, ch + 6, SEC_RANDOM_LEN);

  sh[0] = SEC_HS_SERVER_HELLO;
  sec_put_be16(sh + 1, 67);
  sh[3] = SEC_PROTO_VERSION;
  sec_put_be16(sh + 4, SEC_SUITE_PSK_SM4_GCM_SM3);
  sec_copy(sh + 6, server_random, SEC_RANDOM_LEN);

  build_transcript(ch, sh, ths);
  derive_okm(psk, crand, server_random, ths, okm);

  // 先填 confirm_s，发送 ServerHello
  hmac_sm3(okm + 72, 32, ths, SEC_SM3_LEN, sh + 38);
  r = io_write_all(io, sh, sizeof(sh));
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    return r;
  }

  // 等待并验证 ClientFinished
  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    return r;
  }
  if (msglen != 35 || msg_type(msg) != SEC_HS_CLIENT_FINISHED) {
    sec_zero(okm, sizeof(okm));
    return SEC_ERR_FORMAT;
  }
  hmac_sm3(okm + 40, 32, ths, SEC_SM3_LEN, expect);
  if (sec_diff(expect, msg + 3, SEC_SM3_LEN)) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return SEC_ERR_AUTH;
  }

  install_keys(c, okm, 0);
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(expect, sizeof(expect));
  sec_zero(ch, sizeof(ch));
  sec_zero(sh, sizeof(sh));
  return SEC_OK;
}

int
sec_record_seal(struct sec_record_ctx *r, uchar type, const uchar *pt,
                uint ptlen, uchar *out, uint *outlen)
{
  uchar nonce[SEC_GCM_NONCE_LEN];

  if (r == 0 || out == 0 || outlen == 0 || (ptlen > 0 && pt == 0))
    return SEC_ERR_FORMAT;
  if (ptlen > SEC_MAX_PLAIN)
    return SEC_ERR_TOO_LONG;

  out[0] = type;
  out[1] = SEC_RECORD_VERSION;
  sec_put_be16(out + 2, ptlen);
  sec_put_be32(nonce, sec_get_be32(r->iv));
  sec_put_be64(nonce + 4, r->seq);
  sm4_gcm_encrypt(r->key, nonce, out, SEC_RECORD_HDR_LEN, pt, ptlen,
                  out + SEC_RECORD_HDR_LEN,
                  out + SEC_RECORD_HDR_LEN + ptlen);
  *outlen = SEC_RECORD_HDR_LEN + ptlen + SEC_GCM_TAG_LEN;
  r->seq++;
  sec_zero(nonce, sizeof(nonce));
  return SEC_OK;
}

int
sec_record_open(struct sec_record_ctx *r, const uchar *in, uint inlen,
                uchar *type, uchar *pt, uint maxlen, uint *ptlen)
{
  uchar nonce[SEC_GCM_NONCE_LEN];
  uchar t;
  uint len;

  if (r == 0 || in == 0 || type == 0 || ptlen == 0 ||
      (inlen > SEC_RECORD_HDR_LEN + SEC_GCM_TAG_LEN && pt == 0))
    return SEC_ERR_FORMAT;
  if (inlen < SEC_RECORD_HDR_LEN + SEC_GCM_TAG_LEN)
    return SEC_ERR_FORMAT;
  if (in[1] != SEC_RECORD_VERSION)
    return SEC_ERR_FORMAT;
  t = in[0];
  len = sec_get_be16(in + 2);
  if (t != SEC_REC_APP && t != SEC_REC_CLOSE)
    return SEC_ERR_FORMAT;
  if (len > SEC_MAX_PLAIN)
    return SEC_ERR_FORMAT;
  if (inlen != SEC_RECORD_HDR_LEN + len + SEC_GCM_TAG_LEN)
    return SEC_ERR_FORMAT;
  if (len > maxlen)
    return SEC_ERR_TOO_LONG;

  sec_put_be32(nonce, sec_get_be32(r->iv));
  sec_put_be64(nonce + 4, r->seq);
  if (sm4_gcm_decrypt(r->key, nonce, in, SEC_RECORD_HDR_LEN,
                      in + SEC_RECORD_HDR_LEN, len,
                      in + SEC_RECORD_HDR_LEN + len, pt) != 0) {
    sec_zero(nonce, sizeof(nonce));
    return SEC_ERR_AUTH;
  }
  r->seq++;
  *type = t;
  *ptlen = len;
  sec_zero(nonce, sizeof(nonce));
  return SEC_OK;
}

int
sec_send(struct sec_chan *c, struct sec_io *io, const uchar *data, uint len)
{
  // xv6 原生用户栈只有 4 KiB，记录缓冲放静态区（xv6 进程单线程，无需可重入）。
  static uchar rec[SEC_RECORD_HDR_LEN + SEC_MAX_PLAIN + SEC_GCM_TAG_LEN];
  uint off = 0, n, outlen;
  int r;

  if (c == 0 || io == 0 || io->write == 0)
    return SEC_ERR_FORMAT;
  if (!c->established)
    return SEC_ERR_STATE;
  if (len > 0 && data == 0)
    return SEC_ERR_FORMAT;

  while (off < len) {
    n = len - off;
    if (n > SEC_MAX_PLAIN)
      n = SEC_MAX_PLAIN;
    r = sec_record_seal(&c->tx, SEC_REC_APP, data + off, n, rec, &outlen);
    if (r != SEC_OK)
      return r;
    r = io_write_all(io, rec, outlen);
    if (r != SEC_OK)
      return r;
    off += n;
  }
  return SEC_OK;
}

int
sec_recv(struct sec_chan *c, struct sec_io *io, uchar *buf, uint maxlen)
{
  uchar hdr[SEC_RECORD_HDR_LEN], tag[SEC_GCM_TAG_LEN];
  uchar nonce[SEC_GCM_NONCE_LEN];
  uchar type;
  uint len;
  int r;

  if (c == 0 || io == 0 || io->read == 0)
    return SEC_ERR_FORMAT;
  if (!c->established)
    return SEC_ERR_STATE;

  r = io_read_all(io, hdr, SEC_RECORD_HDR_LEN);
  if (r != SEC_OK)
    return r;
  if (hdr[1] != SEC_RECORD_VERSION)
    return SEC_ERR_FORMAT;
  type = hdr[0];
  len = sec_get_be16(hdr + 2);
  if (type != SEC_REC_APP && type != SEC_REC_CLOSE)
    return SEC_ERR_FORMAT;
  if (len > SEC_MAX_PLAIN)
    return SEC_ERR_FORMAT;
  if (len > maxlen)
    return SEC_ERR_TOO_LONG;
  if (len > 0 && buf == 0)
    return SEC_ERR_FORMAT;

  // 先把密文读入调用方缓冲区（认证失败时不暴露明文，也不推进序号）。
  if (len > 0) {
    r = io_read_all(io, buf, len);
    if (r != SEC_OK)
      return r;
  }
  r = io_read_all(io, tag, SEC_GCM_TAG_LEN);
  if (r != SEC_OK)
    return r;

  sec_put_be32(nonce, sec_get_be32(c->rx.iv));
  sec_put_be64(nonce + 4, c->rx.seq);
  if (sm4_gcm_decrypt(c->rx.key, nonce, hdr, SEC_RECORD_HDR_LEN, buf, len,
                      tag, buf) != 0) {
    sec_zero(nonce, sizeof(nonce));
    sec_zero(tag, sizeof(tag));
    return SEC_ERR_AUTH;
  }
  c->rx.seq++;
  sec_zero(nonce, sizeof(nonce));
  sec_zero(tag, sizeof(tag));
  if (type == SEC_REC_CLOSE)
    return len == 0 ? 0 : SEC_ERR_FORMAT;
  return (int)len;
}

int
sec_close(struct sec_chan *c, struct sec_io *io)
{
  uchar rec[SEC_RECORD_HDR_LEN + SEC_GCM_TAG_LEN];
  uint outlen;
  int r;

  if (c == 0 || io == 0 || io->write == 0)
    return SEC_ERR_FORMAT;
  if (!c->established)
    return SEC_ERR_STATE;
  r = sec_record_seal(&c->tx, SEC_REC_CLOSE, 0, 0, rec, &outlen);
  if (r != SEC_OK)
    return r;
  return io_write_all(io, rec, outlen);
}

void
sec_destroy(struct sec_chan *c)
{
  if (c)
    sec_zero(c, sizeof(*c));
}
