// SPDX-License-Identifier: BSD-2-Clause
//
// 内核侧密码算法：复用用户态 libsec 的纯 C 实现（SM4-GCM、AES-128-GCM、
// ChaCha20-Poly1305；均不依赖 libc）。
#include "../user/libsec/sm4.c"
#include "../user/libsec/aes.c"
#include "../user/libsec/chacha20.c"
