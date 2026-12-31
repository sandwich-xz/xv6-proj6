// SPDX-License-Identifier: BSD-2-Clause
//
// libsec：xv6 用户态国密算法库与安全记录层。
//
// 提供：
//   - SM3 哈希（GB/T 32905-2016）
//   - HMAC-SM3（RFC 2104）、HKDF-SM3（RFC 5869 的 HMAC-SM3 版本）
//   - SM4 分组密码（GB/T 32907-2016）
//   - SM4-GCM 认证加密（GCM 模式，96 位 nonce，128 位 tag）
//   - 基于预共享密钥（PSK）的双向认证握手与记录层
//
// 该库不依赖 libc、不做动态分配，xv6 用户程序与宿主机测试共用。
// 注意：这是“国密算法安全通道”，不是完整 TLCP/TLS，也不含证书体系。
#ifndef XV6_LIBSEC_H
#define XV6_LIBSEC_H

#include "kernel/types.h"

#define SEC_SM3_LEN 32
#define SEC_SM4_KEY_LEN 16
#define SEC_SM4_BLOCK_LEN 16
#define SEC_GCM_NONCE_LEN 12
#define SEC_GCM_TAG_LEN 16
#define SEC_PSK_LEN 32
#define SEC_RANDOM_LEN 32

// 单条记录明文上限：远小于 TCP 接收缓冲（4 KiB），便于后续下沉到内核。
#define SEC_MAX_PLAIN 1024

// 记录头：type(1) | version(1) | length(2, 大端，等于明文长度)
#define SEC_RECORD_HDR_LEN 4
#define SEC_RECORD_VERSION 1

#define SEC_REC_APP 1
#define SEC_REC_CLOSE 2

// 握手消息类型（明文帧：type(1) | len(2, 大端) | body）
#define SEC_HS_CLIENT_HELLO 1
#define SEC_HS_SERVER_HELLO 2
#define SEC_HS_CLIENT_FINISHED 3
#define SEC_PROTO_VERSION 1
// 私有套件号：PSK + SM4-GCM + SM3（不是 IANA/TLS 注册值）
#define SEC_SUITE_PSK_SM4_GCM_SM3 0xe001
// 私有套件号：SM2 静态身份签名认证 + 临时 SM2 曲线 ECDH + SM4-GCM + SM3
#define SEC_SUITE_SM2_SM4_GCM_SM3 0xe002
// 私有套件号：PSK + AES-128-GCM + SHA-256 / PSK + ChaCha20-Poly1305 + SHA-256
#define SEC_SUITE_PSK_AES128_GCM_SHA256 0xe003
#define SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256 0xe004
// 私有套件号：GM/T 0003.3 SM2 双向密钥交换 + SM4-GCM + SM3
#define SEC_SUITE_SM2_KEX_SM4_GCM_SM3 0xe005

// 记录层 AEAD 选择
#define SEC_CIPHER_SM4_GCM 0
#define SEC_CIPHER_AES128_GCM 1
#define SEC_CIPHER_CHACHA20_POLY1305 2

#define SEC_OK 0
#define SEC_ERR_IO -1
#define SEC_ERR_AUTH -2
#define SEC_ERR_FORMAT -3
#define SEC_ERR_STATE -4
#define SEC_ERR_TOO_LONG -5
#define SEC_ERR_EOF -6
#define SEC_ERR_TRUNC -7

// 字节流读写回调。read 读满 len 返回 len，正常 EOF 返回 0，其他返回 <0；
// write 写满 len 返回 len，否则返回 <0。由调用方按 xv6 socket / 内存队列实现。
struct sec_io {
  void *ctx;
  int (*read)(void *ctx, uchar *buf, uint len);
  int (*write)(void *ctx, uchar *buf, uint len);
};

// ---------------- SM3 ----------------
struct sm3_ctx {
  uint32 h[8];
  uint64 total; // 已处理的字节数
  uchar buf[64];
  uint buf_len;
};

void sm3_init(struct sm3_ctx *c);
void sm3_update(struct sm3_ctx *c, const uchar *data, uint len);
void sm3_final(struct sm3_ctx *c, uchar out[SEC_SM3_LEN]);
void sm3_hash(const uchar *data, uint len, uchar out[SEC_SM3_LEN]);

// ---------------- HMAC-SM3 / HKDF-SM3 ----------------
struct hmac_sm3_ctx {
  struct sm3_ctx inner;
  uchar opad[64];
};

void hmac_sm3_init(struct hmac_sm3_ctx *c, const uchar *key, uint klen);
void hmac_sm3_update(struct hmac_sm3_ctx *c, const uchar *data, uint len);
void hmac_sm3_final(struct hmac_sm3_ctx *c, uchar out[SEC_SM3_LEN]);
void hmac_sm3(const uchar *key, uint klen, const uchar *data, uint dlen,
              uchar out[SEC_SM3_LEN]);

void hkdf_sm3_extract(const uchar *salt, uint slen, const uchar *ikm,
                      uint ilen, uchar out[SEC_SM3_LEN]);
void hkdf_sm3_expand(const uchar *prk, uint prklen, const uchar *info,
                     uint ilen, uchar *out, uint olen);

// ---------------- SHA-256 / HMAC-SHA256 / HKDF-SHA256 ----------------
#define SEC_SHA256_LEN 32
struct sha256_ctx {
  uint32 h[8];
  uint64 total;
  uchar buf[64];
  uint buf_len;
};
struct hmac_sha256_ctx {
  struct sha256_ctx inner;
  uchar opad[64];
};

void sha256_init(struct sha256_ctx *c);
void sha256_update(struct sha256_ctx *c, const uchar *data, uint len);
void sha256_final(struct sha256_ctx *c, uchar out[SEC_SHA256_LEN]);
void sha256_hash(const uchar *data, uint len, uchar out[SEC_SHA256_LEN]);
void hmac_sha256_init(struct hmac_sha256_ctx *c, const uchar *key, uint klen);
void hmac_sha256_update(struct hmac_sha256_ctx *c, const uchar *data, uint len);
void hmac_sha256_final(struct hmac_sha256_ctx *c, uchar out[SEC_SHA256_LEN]);
void hmac_sha256(const uchar *key, uint klen, const uchar *data, uint dlen,
                 uchar out[SEC_SHA256_LEN]);
void hkdf_sha256_extract(const uchar *salt, uint slen, const uchar *ikm,
                         uint ilen, uchar out[SEC_SHA256_LEN]);
void hkdf_sha256_expand(const uchar *prk, uint prklen, const uchar *info,
                        uint ilen, uchar *out, uint olen);

// ---------------- AES-128 / AES-128-GCM ----------------
struct aes128_ctx {
  uint32 rk[44];
};
void aes128_setkey_enc(struct aes128_ctx *c, const uchar key[16]);
void aes128_encrypt_block(const struct aes128_ctx *c, const uchar in[16],
                          uchar out[16]);
int aes128_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                       uint alen, const uchar *pt, uint ptlen, uchar *ct,
                       uchar *tag);
int aes128_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                       uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                       uchar *pt);

// ---------------- ChaCha20-Poly1305 (RFC 8439) ----------------
int chacha20_poly1305_encrypt(const uchar key[32], const uchar nonce[12],
                              const uchar *aad, uint alen, const uchar *pt,
                              uint ptlen, uchar *ct, uchar tag[16]);
int chacha20_poly1305_decrypt(const uchar key[32], const uchar nonce[12],
                              const uchar *aad, uint alen, const uchar *ct,
                              uint ctlen, const uchar *tag, uchar *pt);

// ---------------- SM4 ----------------
struct sm4_ctx {
  uint32 rk[32];
};

void sm4_setkey_enc(struct sm4_ctx *c, const uchar key[16]);
void sm4_setkey_dec(struct sm4_ctx *c, const uchar key[16]);
void sm4_encrypt_block(const struct sm4_ctx *c, const uchar in[16],
                       uchar out[16]);
void sm4_decrypt_block(const struct sm4_ctx *c, const uchar in[16],
                       uchar out[16]);

// ---------------- SM4-GCM ----------------
// 成功返回 0；解密认证失败返回 -1 且不写出明文。
int sm4_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                    uint alen, const uchar *pt, uint ptlen, uchar *ct,
                    uchar *tag);
int sm4_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                    uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                    uchar *pt);

// ---------------- SM2（GM/T 0003 曲线与签名，SM3 杂凑；默认 ID "1234567812345678"） ----------------
#define SEC_SM2_PRIV_LEN 32
#define SEC_SM2_PUB_LEN 65 // 0x04 || X(32) || Y(32)
#define SEC_SM2_SIG_LEN 64 // r(32) || s(32)

// 从私钥推导未压缩公钥；私钥必须在 [1, n-1]。
int sm2_pub_from_priv(const uchar priv[SEC_SM2_PRIV_LEN],
                      uchar pub[SEC_SM2_PUB_LEN]);
// 由 32 字节种子确定性派生密钥对（演示/测试用；种子有足够熵时可用于临时密钥）。
int sm2_keygen_from_seed(const uchar seed[32], uchar priv[SEC_SM2_PRIV_LEN],
                         uchar pub[SEC_SM2_PUB_LEN]);
// rand32 提供签名随机性（内部用 HMAC-SM3(rand32, e||ctr) 派生 k）。
int sm2_sign(const uchar priv[SEC_SM2_PRIV_LEN], const uchar *msg, uint msglen,
             const uchar rand32[32], uchar sig[SEC_SM2_SIG_LEN]);
int sm2_verify(const uchar pub[SEC_SM2_PUB_LEN], const uchar *msg, uint msglen,
               const uchar sig[SEC_SM2_SIG_LEN]);
// SM2 曲线 ECDH：shared = x(priv * peer_pub)。
int sm2_ecdh(const uchar priv[SEC_SM2_PRIV_LEN],
             const uchar pub[SEC_SM2_PUB_LEN], uchar shared[32]);
// SM2 公钥加密/解密（GB/T 32918.4 格式：C1(0x04||x||y, 65B) || C3(32B) || C2）。
// rand32 用于经 HMAC-SM3 派生临时 k；密文长度为 65 + 32 + msglen。
int sm2_encrypt(const uchar pub[SEC_SM2_PUB_LEN], const uchar *msg,
                uint msglen, const uchar rand32[32], uchar *out, uint maxout,
                uint *outlen);
int sm2_decrypt(const uchar priv[SEC_SM2_PRIV_LEN], const uchar *ct,
                uint ctlen, uchar *msg, uint maxmsg, uint *msglen);
// SM2 密钥交换协议（GM/T 0003.3 / GB/T 32918.3）：
// A 发起方发送 RA=[rA]G；B 响应方返回 RB=[rB]G 和确认值 SB；
// A 验证 SB 后返回 SA；B 验证 SA_expect==SA 后密钥协商成功。
// 双方得到相同的 klen 字节共享密钥 key。ID 为字节串（可为空但建议使用标准默认 ID）。
int sm2_kex_pub(const uchar rand[SEC_SM2_PRIV_LEN],
                uchar R[SEC_SM2_PUB_LEN]);
int sm2_kex_A(const uchar dA[SEC_SM2_PRIV_LEN],
              const uchar rA[SEC_SM2_PRIV_LEN], const uchar pubB[SEC_SM2_PUB_LEN],
              const uchar RB[SEC_SM2_PUB_LEN], const uchar *SB,
              const uchar *idA, uint idAlen, const uchar *idB, uint idBlen,
              uchar *key, uint klen, uchar SA[SEC_SM3_LEN]);
int sm2_kex_B(const uchar dB[SEC_SM2_PRIV_LEN],
              const uchar rB[SEC_SM2_PRIV_LEN], const uchar pubA[SEC_SM2_PUB_LEN],
              const uchar RA[SEC_SM2_PUB_LEN],
              const uchar *idA, uint idAlen, const uchar *idB, uint idBlen,
              uchar *key, uint klen, uchar RB[SEC_SM2_PUB_LEN],
              uchar SB[SEC_SM3_LEN], uchar SA_expect[SEC_SM3_LEN]);

// ---------------- 记录层 ----------------
// 每个方向独立密钥；nonce = iv(4) || seq(8, 大端)；seq 从 0 递增，严格校验。
struct sec_record_ctx {
  uchar key[32];
  uchar iv[4];
  uint64 seq;
  int cipher; // SEC_CIPHER_*，0 为 SM4-GCM
};

struct sec_chan {
  int established;
  struct sec_record_ctx tx;
  struct sec_record_ctx rx;
};

int sec_record_seal(struct sec_record_ctx *r, uchar type, const uchar *pt,
                    uint ptlen, uchar *out, uint *outlen);
int sec_record_open(struct sec_record_ctx *r, const uchar *in, uint inlen,
                    uchar *type, uchar *pt, uint maxlen, uint *ptlen);

// 客户端/服务端握手。random 由调用方提供 32 字节随机数（xv6 下读 /dev/urandom）。
int sec_handshake_client(struct sec_chan *c, struct sec_io *io,
                         const uchar psk[SEC_PSK_LEN],
                         const uchar client_random[SEC_RANDOM_LEN]);
int sec_handshake_server(struct sec_chan *c, struct sec_io *io,
                         const uchar psk[SEC_PSK_LEN],
                         const uchar server_random[SEC_RANDOM_LEN]);

// SM2 套件：双方预置各自的静态私钥与对端静态公钥（无证书，验证方需预置对端公钥）。
int sec_handshake_client_sm2(struct sec_chan *c, struct sec_io *io,
                             const uchar client_static_priv[SEC_SM2_PRIV_LEN],
                             const uchar server_static_pub[SEC_SM2_PUB_LEN],
                             const uchar client_random[SEC_RANDOM_LEN]);
int sec_handshake_server_sm2(struct sec_chan *c, struct sec_io *io,
                             const uchar server_static_priv[SEC_SM2_PRIV_LEN],
                             const uchar client_static_pub[SEC_SM2_PUB_LEN],
                             const uchar server_random[SEC_RANDOM_LEN]);
// 使用 GM/T 0003.3 SM2 密钥交换协议（含密钥确认 SA/SB）的握手套件。
int sec_handshake_client_sm2kex(struct sec_chan *c, struct sec_io *io,
                                const uchar client_static_priv[SEC_SM2_PRIV_LEN],
                                const uchar server_static_pub[SEC_SM2_PUB_LEN],
                                const uchar client_random[SEC_RANDOM_LEN]);
int sec_handshake_server_sm2kex(struct sec_chan *c, struct sec_io *io,
                                const uchar server_static_priv[SEC_SM2_PRIV_LEN],
                                const uchar client_static_pub[SEC_SM2_PUB_LEN],
                                const uchar server_random[SEC_RANDOM_LEN]);

// PSK + 国际算法套件（SHA-256 握手/KDF）：
// suite = SEC_SUITE_PSK_AES128_GCM_SHA256 或 SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256。
int sec_handshake_client_intl(struct sec_chan *c, struct sec_io *io,
                              const uchar psk[SEC_PSK_LEN],
                              const uchar client_random[SEC_RANDOM_LEN],
                              int suite);
int sec_handshake_server_intl(struct sec_chan *c, struct sec_io *io,
                              const uchar psk[SEC_PSK_LEN],
                              const uchar server_random[SEC_RANDOM_LEN],
                              int suite);

int sec_send(struct sec_chan *c, struct sec_io *io, const uchar *data,
             uint len);
// 返回一条应用记录的明文字节数；0 表示收到 close_notify；<0 为错误码。
int sec_recv(struct sec_chan *c, struct sec_io *io, uchar *buf, uint maxlen);
int sec_close(struct sec_chan *c, struct sec_io *io);
void sec_destroy(struct sec_chan *c);

#endif
