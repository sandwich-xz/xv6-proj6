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
derive_okm_ikm(const uchar *ikm, uint ikmlen, const uchar cr[SEC_RANDOM_LEN],
               const uchar sr[SEC_RANDOM_LEN], const uchar ths[SEC_SM3_LEN],
               const char *label, uchar okm[OKM_LEN])
{
  uchar salt[64], prk[SEC_SM3_LEN], info[10 + SEC_SM3_LEN];

  sec_copy(salt, cr, SEC_RANDOM_LEN);
  sec_copy(salt + SEC_RANDOM_LEN, sr, SEC_RANDOM_LEN);
  hkdf_sm3_extract(salt, sizeof(salt), ikm, ikmlen, prk);
  sec_copy(info, label, 10);
  sec_copy(info + 10, ths, SEC_SM3_LEN);
  hkdf_sm3_expand(prk, SEC_SM3_LEN, info, sizeof(info), okm, OKM_LEN);

  sec_zero(salt, sizeof(salt));
  sec_zero(prk, sizeof(prk));
  sec_zero(info, sizeof(info));
}

static void
derive_okm(const uchar psk[SEC_PSK_LEN], const uchar cr[SEC_RANDOM_LEN],
           const uchar sr[SEC_RANDOM_LEN], const uchar ths[SEC_SM3_LEN],
           uchar okm[OKM_LEN])
{
  derive_okm_ikm(psk, SEC_PSK_LEN, cr, sr, ths, "xv6-sec-v1", okm);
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
  c->tx.cipher = SEC_CIPHER_SM4_GCM;
  c->rx.cipher = SEC_CIPHER_SM4_GCM;
  c->established = 1;
}

#define OKM_INTL_LEN (32 + 32 + 4 + 4 + 32 + 32)

static void
install_keys_intl(struct sec_chan *c, const uchar okm[OKM_INTL_LEN],
                  int is_client, int cipher)
{
  const uchar *c2s_key = okm;
  const uchar *s2c_key = okm + 32;
  const uchar *c2s_iv = okm + 64;
  const uchar *s2c_iv = okm + 68;

  sec_zero(c, sizeof(*c));
  if (is_client) {
    sec_copy(c->tx.key, c2s_key, 32);
    sec_copy(c->tx.iv, c2s_iv, 4);
    sec_copy(c->rx.key, s2c_key, 32);
    sec_copy(c->rx.iv, s2c_iv, 4);
  } else {
    sec_copy(c->tx.key, s2c_key, 32);
    sec_copy(c->tx.iv, s2c_iv, 4);
    sec_copy(c->rx.key, c2s_key, 32);
    sec_copy(c->rx.iv, c2s_iv, 4);
  }
  c->tx.seq = 0;
  c->rx.seq = 0;
  c->tx.cipher = cipher;
  c->rx.cipher = cipher;
  c->established = 1;
}

static void
derive_okm_intl(const uchar psk[SEC_PSK_LEN],
                const uchar cr[SEC_RANDOM_LEN], const uchar sr[SEC_RANDOM_LEN],
                const uchar ths[SEC_SHA256_LEN], const char *label,
                uchar okm[OKM_INTL_LEN])
{
  uchar salt[64], prk[SEC_SHA256_LEN], info[10 + SEC_SHA256_LEN];

  sec_copy(salt, cr, SEC_RANDOM_LEN);
  sec_copy(salt + SEC_RANDOM_LEN, sr, SEC_RANDOM_LEN);
  hkdf_sha256_extract(salt, sizeof(salt), psk, SEC_PSK_LEN, prk);
  sec_copy(info, label, 10);
  sec_copy(info + 10, ths, SEC_SHA256_LEN);
  hkdf_sha256_expand(prk, SEC_SHA256_LEN, info, sizeof(info), okm,
                     OKM_INTL_LEN);
  sec_zero(salt, sizeof(salt));
  sec_zero(prk, sizeof(prk));
  sec_zero(info, sizeof(info));
}

static void
build_transcript_intl(const uchar *ch, const uchar *sh,
                      uchar ths[SEC_SHA256_LEN])
{
  struct sha256_ctx sc;

  sha256_init(&sc);
  sha256_update(&sc, ch, 38);
  sha256_update(&sc, sh, 38);
  sha256_final(&sc, ths);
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

// ---------------- SM2 套件握手（静态身份签名 + 临时 ECDH） ----------------
//
// CH: version(1) suite(2)=0xe002 client_random(32) client_eph_pub(65)         [msg 103]
// SH: version(1) suite(2) server_random(32) server_eph_pub(65) server_sig(64) [msg 167]
// CF: client_sig(64)                                                        [msg 67]
//
// 双方各自持有静态 SM2 私钥并预置对端静态公钥（演示程序用固定 demo 身份）。
//   - 服务端签名 CH||SH前缀（206 字节，不含 server_sig 本身）
//   - 客户端验签后用自身静态私钥签名完整 CH||SH（270 字节）
//   - shared = x(client_eph_priv * server_eph_pub) = x(server_eph_priv * client_eph_pub)
//   - THS = SM3(CH||SH)，OKM 由 HKDF-SM3(salt=随机数, IKM=shared, info="xv6-sec-v2"||THS) 派生
int
sec_handshake_client_sm2(struct sec_chan *c, struct sec_io *io,
                         const uchar client_static_priv[SEC_SM2_PRIV_LEN],
                         const uchar server_static_pub[SEC_SM2_PUB_LEN],
                         const uchar client_random[SEC_RANDOM_LEN])
{
  static uchar ch[103], sh[167], trans[270], okm[OKM_LEN], ths[SEC_SM3_LEN];
  static uchar eph_seed[32], eph_priv[32], eph_pub[SEC_SM2_PUB_LEN];
  static uchar sig[SEC_SM2_SIG_LEN], rand_sign[32], shared[32];
  uchar cf[67];
  struct sm3_ctx sc;
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 ||
      client_static_priv == 0 || server_static_pub == 0 ||
      client_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  hmac_sm3(client_random, 32, (const uchar *)"xv6-sm2-eph", 11, eph_seed);
  if (sm2_keygen_from_seed(eph_seed, eph_priv, eph_pub) != 0)
    return SEC_ERR_AUTH;

  ch[0] = SEC_HS_CLIENT_HELLO;
  sec_put_be16(ch + 1, 100);
  ch[3] = SEC_PROTO_VERSION;
  sec_put_be16(ch + 4, SEC_SUITE_SM2_SM4_GCM_SM3);
  sec_copy(ch + 6, client_random, SEC_RANDOM_LEN);
  sec_copy(ch + 38, eph_pub, SEC_SM2_PUB_LEN);
  r = io_write_all(io, ch, sizeof(ch));
  if (r != SEC_OK)
    return r;

  r = hs_recv(io, sh, sizeof(sh), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(sh) || sh[0] != SEC_HS_SERVER_HELLO ||
      sh[3] != SEC_PROTO_VERSION ||
      sec_get_be16(sh + 4) != SEC_SUITE_SM2_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;

  // 服务端签名覆盖 CH || SH 前缀（到 server_eph_pub 为止，共 206 字节）
  sec_copy(trans, ch, 103);
  sec_copy(trans + 103, sh, 103);
  if (sm2_verify(server_static_pub, trans, 206, sh + 103) != 0)
    return SEC_ERR_AUTH;

  if (sm2_ecdh(eph_priv, sh + 38, shared) != 0)
    return SEC_ERR_AUTH;

  // 客户端签名覆盖完整 CH||SH
  sec_copy(trans, ch, 103);
  sec_copy(trans + 103, sh, sizeof(sh));
  sm3_init(&sc);
  sm3_update(&sc, trans, sizeof(trans));
  sm3_final(&sc, ths);

  hmac_sm3(client_random, 32, (const uchar *)"xv6-sm2-sign", 12, rand_sign);
  if (sm2_sign(client_static_priv, trans, sizeof(trans), rand_sign, sig) != 0)
    return SEC_ERR_AUTH;
  cf[0] = SEC_HS_CLIENT_FINISHED;
  sec_put_be16(cf + 1, SEC_SM2_SIG_LEN);
  sec_copy(cf + 3, sig, SEC_SM2_SIG_LEN);
  r = io_write_all(io, cf, sizeof(cf));
  if (r != SEC_OK)
    return r;

  derive_okm_ikm(shared, 32, client_random, sh + 6, ths, "xv6-sec-v2", okm);
  install_keys(c, okm, 1);

  sec_zero(eph_seed, sizeof(eph_seed));
  sec_zero(eph_priv, sizeof(eph_priv));
  sec_zero(shared, sizeof(shared));
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(trans, sizeof(trans));
  sec_zero(rand_sign, sizeof(rand_sign));
  sec_zero(sig, sizeof(sig));
  sec_zero(cf, sizeof(cf));
  return SEC_OK;
}

int
sec_handshake_server_sm2(struct sec_chan *c, struct sec_io *io,
                         const uchar server_static_priv[SEC_SM2_PRIV_LEN],
                         const uchar client_static_pub[SEC_SM2_PUB_LEN],
                         const uchar server_random[SEC_RANDOM_LEN])
{
  static uchar ch[103], sh[167], trans[270], okm[OKM_LEN], ths[SEC_SM3_LEN];
  static uchar eph_seed[32], eph_priv[32], eph_pub[SEC_SM2_PUB_LEN];
  static uchar sig[SEC_SM2_SIG_LEN], rand_sign[32], shared[32];
  uchar cf[67];
  struct sm3_ctx sc;
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 ||
      server_static_priv == 0 || client_static_pub == 0 ||
      server_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  r = hs_recv(io, ch, sizeof(ch), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(ch) || ch[0] != SEC_HS_CLIENT_HELLO ||
      ch[3] != SEC_PROTO_VERSION ||
      sec_get_be16(ch + 4) != SEC_SUITE_SM2_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;

  hmac_sm3(server_random, 32, (const uchar *)"xv6-sm2-eph", 11, eph_seed);
  if (sm2_keygen_from_seed(eph_seed, eph_priv, eph_pub) != 0)
    return SEC_ERR_AUTH;

  sh[0] = SEC_HS_SERVER_HELLO;
  sec_put_be16(sh + 1, 164);
  sh[3] = SEC_PROTO_VERSION;
  sec_put_be16(sh + 4, SEC_SUITE_SM2_SM4_GCM_SM3);
  sec_copy(sh + 6, server_random, SEC_RANDOM_LEN);
  sec_copy(sh + 38, eph_pub, SEC_SM2_PUB_LEN);

  sec_copy(trans, ch, 103);
  sec_copy(trans + 103, sh, 103);
  hmac_sm3(server_random, 32, (const uchar *)"xv6-sm2-sign", 12, rand_sign);
  if (sm2_sign(server_static_priv, trans, 206, rand_sign, sig) != 0)
    return SEC_ERR_AUTH;
  sec_copy(sh + 103, sig, SEC_SM2_SIG_LEN);
  r = io_write_all(io, sh, sizeof(sh));
  if (r != SEC_OK)
    return r;

  if (sm2_ecdh(eph_priv, ch + 38, shared) != 0)
    return SEC_ERR_AUTH;

  r = hs_recv(io, cf, sizeof(cf), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(cf) || cf[0] != SEC_HS_CLIENT_FINISHED)
    return SEC_ERR_FORMAT;

  sec_copy(trans, ch, 103);
  sec_copy(trans + 103, sh, sizeof(sh));
  if (sm2_verify(client_static_pub, trans, sizeof(trans), cf + 3) != 0)
    return SEC_ERR_AUTH;
  sm3_init(&sc);
  sm3_update(&sc, trans, sizeof(trans));
  sm3_final(&sc, ths);

  derive_okm_ikm(shared, 32, ch + 6, server_random, ths, "xv6-sec-v2", okm);
  install_keys(c, okm, 0);

  sec_zero(eph_seed, sizeof(eph_seed));
  sec_zero(eph_priv, sizeof(eph_priv));
  sec_zero(shared, sizeof(shared));
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(trans, sizeof(trans));
  sec_zero(rand_sign, sizeof(rand_sign));
  sec_zero(sig, sizeof(sig));
  sec_zero(cf, sizeof(cf));
  return SEC_OK;
}

// ---------------- PSK + 国际算法套件（SHA-256 握手/KDF） ----------------

int
sec_handshake_client_intl(struct sec_chan *c, struct sec_io *io,
                          const uchar psk[SEC_PSK_LEN],
                          const uchar client_random[SEC_RANDOM_LEN],
                          int suite)
{
  uchar ch[38], msg[128], ths[SEC_SHA256_LEN], okm[OKM_INTL_LEN];
  uchar expect[SEC_SHA256_LEN], confirm[SEC_SHA256_LEN], cf[35];
  const char *label;
  int cipher, r;
  uint msglen;

  if (suite == SEC_SUITE_PSK_AES128_GCM_SHA256) {
    label = "xv6-sec-v3";
    cipher = SEC_CIPHER_AES128_GCM;
  } else if (suite == SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256) {
    label = "xv6-sec-v4";
    cipher = SEC_CIPHER_CHACHA20_POLY1305;
  } else {
    return SEC_ERR_FORMAT;
  }
  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 || psk == 0 ||
      client_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  ch[0] = SEC_HS_CLIENT_HELLO;
  sec_put_be16(ch + 1, 35);
  ch[3] = SEC_PROTO_VERSION;
  sec_put_be16(ch + 4, (uint)suite);
  sec_copy(ch + 6, client_random, SEC_RANDOM_LEN);
  r = io_write_all(io, ch, sizeof(ch));
  if (r != SEC_OK)
    return r;

  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != 70 || msg_type(msg) != SEC_HS_SERVER_HELLO ||
      msg[3] != SEC_PROTO_VERSION || sec_get_be16(msg + 4) != (uint)suite)
    return SEC_ERR_FORMAT;

  build_transcript_intl(ch, msg, ths);
  derive_okm_intl(psk, client_random, msg + 6, ths, label, okm);

  hmac_sha256(okm + 104, 32, ths, SEC_SHA256_LEN, expect);
  if (sec_diff(expect, msg + 38, SEC_SHA256_LEN)) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return SEC_ERR_AUTH;
  }
  hmac_sha256(okm + 72, 32, ths, SEC_SHA256_LEN, confirm);
  cf[0] = SEC_HS_CLIENT_FINISHED;
  sec_put_be16(cf + 1, 32);
  sec_copy(cf + 3, confirm, SEC_SHA256_LEN);
  r = io_write_all(io, cf, sizeof(cf));
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return r;
  }
  install_keys_intl(c, okm, 1, cipher);
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(expect, sizeof(expect));
  sec_zero(confirm, sizeof(confirm));
  sec_zero(ch, sizeof(ch));
  sec_zero(cf, sizeof(cf));
  return SEC_OK;
}

int
sec_handshake_server_intl(struct sec_chan *c, struct sec_io *io,
                          const uchar psk[SEC_PSK_LEN],
                          const uchar server_random[SEC_RANDOM_LEN],
                          int suite)
{
  uchar msg[128], ch[38], sh[70], ths[SEC_SHA256_LEN], okm[OKM_INTL_LEN];
  uchar expect[SEC_SHA256_LEN];
  const char *label;
  int cipher, r;
  uint msglen;

  if (suite == SEC_SUITE_PSK_AES128_GCM_SHA256) {
    label = "xv6-sec-v3";
    cipher = SEC_CIPHER_AES128_GCM;
  } else if (suite == SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256) {
    label = "xv6-sec-v4";
    cipher = SEC_CIPHER_CHACHA20_POLY1305;
  } else {
    return SEC_ERR_FORMAT;
  }
  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 || psk == 0 ||
      server_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != 38 || msg_type(msg) != SEC_HS_CLIENT_HELLO ||
      msg[3] != SEC_PROTO_VERSION || sec_get_be16(msg + 4) != (uint)suite)
    return SEC_ERR_FORMAT;
  sec_copy(ch, msg, sizeof(ch));

  sh[0] = SEC_HS_SERVER_HELLO;
  sec_put_be16(sh + 1, 67);
  sh[3] = SEC_PROTO_VERSION;
  sec_put_be16(sh + 4, (uint)suite);
  sec_copy(sh + 6, server_random, SEC_RANDOM_LEN);

  build_transcript_intl(ch, sh, ths);
  derive_okm_intl(psk, ch + 6, server_random, ths, label, okm);
  hmac_sha256(okm + 104, 32, ths, SEC_SHA256_LEN, sh + 38);
  r = io_write_all(io, sh, sizeof(sh));
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    return r;
  }

  r = hs_recv(io, msg, sizeof(msg), &msglen);
  if (r != SEC_OK) {
    sec_zero(okm, sizeof(okm));
    return r;
  }
  if (msglen != 35 || msg_type(msg) != SEC_HS_CLIENT_FINISHED) {
    sec_zero(okm, sizeof(okm));
    return SEC_ERR_FORMAT;
  }
  hmac_sha256(okm + 72, 32, ths, SEC_SHA256_LEN, expect);
  if (sec_diff(expect, msg + 3, SEC_SHA256_LEN)) {
    sec_zero(okm, sizeof(okm));
    sec_zero(ths, sizeof(ths));
    return SEC_ERR_AUTH;
  }
  install_keys_intl(c, okm, 0, cipher);
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(expect, sizeof(expect));
  sec_zero(ch, sizeof(ch));
  sec_zero(sh, sizeof(sh));
  return SEC_OK;
}

static int
sec_aead_encrypt(int cipher, const uchar *key, const uchar *nonce,
                 const uchar *aad, uint alen, const uchar *pt, uint ptlen,
                 uchar *ct, uchar *tag)
{
  switch (cipher) {
  case SEC_CIPHER_SM4_GCM:
    return sm4_gcm_encrypt(key, nonce, aad, alen, pt, ptlen, ct, tag);
  case SEC_CIPHER_AES128_GCM:
    return aes128_gcm_encrypt(key, nonce, aad, alen, pt, ptlen, ct, tag);
  case SEC_CIPHER_CHACHA20_POLY1305:
    return chacha20_poly1305_encrypt(key, nonce, aad, alen, pt, ptlen, ct,
                                     tag);
  default:
    return -1;
  }
}

static int
sec_aead_decrypt(int cipher, const uchar *key, const uchar *nonce,
                 const uchar *aad, uint alen, const uchar *ct, uint ctlen,
                 const uchar *tag, uchar *pt)
{
  switch (cipher) {
  case SEC_CIPHER_SM4_GCM:
    return sm4_gcm_decrypt(key, nonce, aad, alen, ct, ctlen, tag, pt);
  case SEC_CIPHER_AES128_GCM:
    return aes128_gcm_decrypt(key, nonce, aad, alen, ct, ctlen, tag, pt);
  case SEC_CIPHER_CHACHA20_POLY1305:
    return chacha20_poly1305_decrypt(key, nonce, aad, alen, ct, ctlen, tag,
                                     pt);
  default:
    return -1;
  }
}

static int
kex_ephemeral(const uchar random[SEC_RANDOM_LEN], const char *label,
              uint labellen, uchar r[32], uchar R[SEC_SM2_PUB_LEN])
{
  uchar seed[32];
  int rv;

  hmac_sm3(random, SEC_RANDOM_LEN, (const uchar *)label, labellen, seed);
  rv = sm2_keygen_from_seed(seed, r, R);
  sec_zero(seed, sizeof(seed));
  return rv;
}

// ---------------- GM/T 0003.3 SM2 密钥交换握手套件（0xe005） ----------------
//
// CH(103): version suite client_random RA(65)
// SH(135): version suite server_random RB(65) SB(32)
// CF(35):  SA(32)
// 双方静态 SM2 密钥对上运行 SM2 密钥交换协议（ID 为默认 1234567812345678），
// 以 KEX 得到的 32 字节共享密钥再经 HKDF-SM3 派生 SM4-GCM 记录层密钥。
int
sec_handshake_client_sm2kex(struct sec_chan *c, struct sec_io *io,
                            const uchar client_static_priv[SEC_SM2_PRIV_LEN],
                            const uchar server_static_pub[SEC_SM2_PUB_LEN],
                            const uchar client_random[SEC_RANDOM_LEN])
{
  static const uchar id[16] = { '1','2','3','4','5','6','7','8',
                                '1','2','3','4','5','6','7','8' };
  static uchar ch[103], sh[135], trans[238], okm[OKM_LEN], ths[SEC_SM3_LEN];
  static uchar rA[32], RA[SEC_SM2_PUB_LEN], SA[SEC_SM3_LEN], kexkey[32];
  uchar cf[35];
  struct sm3_ctx sc;
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 ||
      client_static_priv == 0 || server_static_pub == 0 ||
      client_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  if (kex_ephemeral(client_random, "xv6-sm2-kex-ra", 14, rA, RA) != 0)
    return SEC_ERR_AUTH;
  ch[0] = SEC_HS_CLIENT_HELLO;
  sec_put_be16(ch + 1, 100);
  ch[3] = SEC_PROTO_VERSION;
  sec_put_be16(ch + 4, SEC_SUITE_SM2_KEX_SM4_GCM_SM3);
  sec_copy(ch + 6, client_random, SEC_RANDOM_LEN);
  sec_copy(ch + 38, RA, SEC_SM2_PUB_LEN);
  r = io_write_all(io, ch, sizeof(ch));
  if (r != SEC_OK)
    return r;

  r = hs_recv(io, sh, sizeof(sh), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(sh) || sh[0] != SEC_HS_SERVER_HELLO ||
      sh[3] != SEC_PROTO_VERSION ||
      sec_get_be16(sh + 4) != SEC_SUITE_SM2_KEX_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;
  if (sm2_kex_A(client_static_priv, rA, server_static_pub, sh + 38, sh + 103,
                id, 16, id, 16, kexkey, 32, SA) != 0)
    return SEC_ERR_AUTH;

  cf[0] = SEC_HS_CLIENT_FINISHED;
  sec_put_be16(cf + 1, 32);
  sec_copy(cf + 3, SA, SEC_SM3_LEN);
  r = io_write_all(io, cf, sizeof(cf));
  if (r != SEC_OK)
    return r;

  sec_copy(trans, ch, sizeof(ch));
  sec_copy(trans + sizeof(ch), sh, sizeof(sh));
  sm3_init(&sc);
  sm3_update(&sc, trans, sizeof(trans));
  sm3_final(&sc, ths);
  derive_okm_ikm(kexkey, 32, client_random, sh + 6, ths, "xv6-sec-v5", okm);
  install_keys(c, okm, 1);

  sec_zero(rA, sizeof(rA));
  sec_zero(kexkey, sizeof(kexkey));
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(trans, sizeof(trans));
  sec_zero(cf, sizeof(cf));
  return SEC_OK;
}

int
sec_handshake_server_sm2kex(struct sec_chan *c, struct sec_io *io,
                            const uchar server_static_priv[SEC_SM2_PRIV_LEN],
                            const uchar client_static_pub[SEC_SM2_PUB_LEN],
                            const uchar server_random[SEC_RANDOM_LEN])
{
  static const uchar id[16] = { '1','2','3','4','5','6','7','8',
                                '1','2','3','4','5','6','7','8' };
  static uchar ch[103], sh[135], trans[238], okm[OKM_LEN], ths[SEC_SM3_LEN];
  static uchar rB[32], RB[SEC_SM2_PUB_LEN], SB[SEC_SM3_LEN];
  static uchar SAexp[SEC_SM3_LEN], kexkey[32];
  uchar cf[35];
  struct sm3_ctx sc;
  uint msglen;
  int r;

  if (c == 0 || io == 0 || io->read == 0 || io->write == 0 ||
      server_static_priv == 0 || client_static_pub == 0 ||
      server_random == 0)
    return SEC_ERR_FORMAT;
  sec_zero(c, sizeof(*c));

  r = hs_recv(io, ch, sizeof(ch), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(ch) || ch[0] != SEC_HS_CLIENT_HELLO ||
      ch[3] != SEC_PROTO_VERSION ||
      sec_get_be16(ch + 4) != SEC_SUITE_SM2_KEX_SM4_GCM_SM3)
    return SEC_ERR_FORMAT;

  if (kex_ephemeral(server_random, "xv6-sm2-kex-rb", 14, rB, RB) != 0)
    return SEC_ERR_AUTH;
  if (sm2_kex_B(server_static_priv, rB, client_static_pub, ch + 38, id, 16,
                id, 16, kexkey, 32, RB, SB, SAexp) != 0)
    return SEC_ERR_AUTH;

  sh[0] = SEC_HS_SERVER_HELLO;
  sec_put_be16(sh + 1, 132);
  sh[3] = SEC_PROTO_VERSION;
  sec_put_be16(sh + 4, SEC_SUITE_SM2_KEX_SM4_GCM_SM3);
  sec_copy(sh + 6, server_random, SEC_RANDOM_LEN);
  sec_copy(sh + 38, RB, SEC_SM2_PUB_LEN);
  sec_copy(sh + 103, SB, SEC_SM3_LEN);
  r = io_write_all(io, sh, sizeof(sh));
  if (r != SEC_OK)
    return r;

  r = hs_recv(io, cf, sizeof(cf), &msglen);
  if (r != SEC_OK)
    return r;
  if (msglen != sizeof(cf) || cf[0] != SEC_HS_CLIENT_FINISHED ||
      sec_diff(cf + 3, SAexp, SEC_SM3_LEN) != 0)
    return SEC_ERR_AUTH;

  sec_copy(trans, ch, sizeof(ch));
  sec_copy(trans + sizeof(ch), sh, sizeof(sh));
  sm3_init(&sc);
  sm3_update(&sc, trans, sizeof(trans));
  sm3_final(&sc, ths);
  derive_okm_ikm(kexkey, 32, ch + 6, server_random, ths, "xv6-sec-v5", okm);
  install_keys(c, okm, 0);

  sec_zero(rB, sizeof(rB));
  sec_zero(kexkey, sizeof(kexkey));
  sec_zero(okm, sizeof(okm));
  sec_zero(ths, sizeof(ths));
  sec_zero(trans, sizeof(trans));
  sec_zero(SAexp, sizeof(SAexp));
  sec_zero(SB, sizeof(SB));
  sec_zero(cf, sizeof(cf));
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
  if (sec_aead_encrypt(r->cipher, r->key, nonce, out, SEC_RECORD_HDR_LEN, pt,
                       ptlen, out + SEC_RECORD_HDR_LEN,
                       out + SEC_RECORD_HDR_LEN + ptlen) != 0) {
    sec_zero(nonce, sizeof(nonce));
    return SEC_ERR_AUTH;
  }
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
  if (sec_aead_decrypt(r->cipher, r->key, nonce, in, SEC_RECORD_HDR_LEN,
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
  if (sec_aead_decrypt(c->rx.cipher, c->rx.key, nonce, hdr, SEC_RECORD_HDR_LEN,
                       buf, len, tag, buf) != 0) {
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
