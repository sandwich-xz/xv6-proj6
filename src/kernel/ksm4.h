// SPDX-License-Identifier: BSD-2-Clause
// 内核可用的 SM4-GCM（复用 user/libsec/sm4.c 的纯 C 实现）。
#ifndef XV6_KSM4_H
#define XV6_KSM4_H

#include "types.h"

int sm4_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                    uint alen, const uchar *pt, uint ptlen, uchar *ct,
                    uchar *tag);
int sm4_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                    uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                    uchar *pt);
int aes128_gcm_encrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                       uint alen, const uchar *pt, uint ptlen, uchar *ct,
                       uchar *tag);
int aes128_gcm_decrypt(const uchar *key, const uchar *nonce, const uchar *aad,
                       uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                       uchar *pt);
int chacha20_poly1305_encrypt(const uchar key[32], const uchar nonce[12],
                              const uchar *aad, uint alen, const uchar *pt,
                              uint ptlen, uchar *ct, uchar tag[16]);
int chacha20_poly1305_decrypt(const uchar key[32], const uchar nonce[12],
                              const uchar *aad, uint alen, const uchar *ct,
                              uint ctlen, const uchar *tag, uchar *pt);

#endif
