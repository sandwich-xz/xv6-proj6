// SPDX-License-Identifier: BSD-2-Clause
//
// 内核侧 SM4-GCM：直接复用用户态 libsec 的纯 C SM4/GCM 实现（无 libc 依赖）。
#include "../user/libsec/sm4.c"
