// SPDX-License-Identifier: BSD-2-Clause
//
// 内部小工具：避免依赖 libc，保证在 xv6 与宿主机测试中行为一致。
#ifndef XV6_LIBSEC_INTERNAL_H
#define XV6_LIBSEC_INTERNAL_H

#include "sec.h"

static inline void
sec_copy(void *dst, const void *src, uint n)
{
  uchar *d = (uchar *)dst;
  const uchar *s = (const uchar *)src;
  while (n-- > 0)
    *d++ = *s++;
}

static inline void
sec_zero(void *dst, uint n)
{
  uchar *d = (uchar *)dst;
  while (n-- > 0)
    *d++ = 0;
}

static inline int
sec_diff(const uchar *a, const uchar *b, uint n)
{
  uchar d = 0;
  uint i;
  for (i = 0; i < n; i++)
    d |= (uchar)(a[i] ^ b[i]);
  return d != 0;
}

static inline uint
sec_get_be16(const uchar *p)
{
  return ((uint)p[0] << 8) | p[1];
}

static inline void
sec_put_be16(uchar *p, uint v)
{
  p[0] = (uchar)(v >> 8);
  p[1] = (uchar)v;
}

static inline uint32
sec_get_be32(const uchar *p)
{
  return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) |
         (uint32)p[3];
}

static inline void
sec_put_be32(uchar *p, uint32 v)
{
  p[0] = (uchar)(v >> 24);
  p[1] = (uchar)(v >> 16);
  p[2] = (uchar)(v >> 8);
  p[3] = (uchar)v;
}

static inline uint64
sec_get_be64(const uchar *p)
{
  return ((uint64)sec_get_be32(p) << 32) | sec_get_be32(p + 4);
}

static inline void
sec_put_be64(uchar *p, uint64 v)
{
  sec_put_be32(p, (uint32)(v >> 32));
  sec_put_be32(p + 4, (uint32)v);
}

#endif
