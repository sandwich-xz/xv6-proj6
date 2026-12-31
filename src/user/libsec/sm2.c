// SPDX-License-Identifier: BSD-2-Clause
//
// SM2 椭圆曲线公钥算法（GM/T 0003 / GB/T 32918 曲线与签名参数）。
//
// 实现内容：
//   - 256 位素域算术（p、n 两个模数）与 Montgomery 乘法
//   - SM2 曲线 Jacobian 点运算与标量乘
//   - 公钥推导、由种子派生密钥对
//   - SM2 签名/验签（默认 ID "1234567812345678"，ZA = SM3(ENTL||ID||a||b||Gx||Gy||Px||Py)）
//   - SM2 曲线 ECDH（shared = x(priv * peer_pub)）
//
// 说明：
//   - 不依赖 libc / 动态分配，xv6 用户态与宿主机测试共用；
//   - 本实现的定位是演示/课程项目级：未做常时间实现与侧信道防护，
//     签名随机性由调用方提供 32 字节随机数，经 HMAC-SM3 派生 k；
//   - 不实现 SM2 加密（C1C2C3）与 GM/T 0003.3 完整双向密钥交换协议；
//     握手里使用 SM2 签名认证 + 临时密钥 ECDH（类似 ECDHE+签名）。
#include "sec_internal.h"

typedef struct {
  uint32 w[8]; // 小端 32 位 limb
} bn;

struct bn_mod {
  bn m;
  bn r2;      // 2^512 mod m
  uint32 n0inv; // -m^{-1} mod 2^32
};

static const char *SM2_P_HEX =
    "FFFFFFFEFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF00000000FFFFFFFFFFFFFFFF";
static const char *SM2_N_HEX =
    "FFFFFFFEFFFFFFFFFFFFFFFFFFFFFFFF7203DF6B21C6052B53BBF40939D54123";
static const char *SM2_A_HEX =
    "FFFFFFFEFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF00000000FFFFFFFFFFFFFFFC";
static const char *SM2_B_HEX =
    "28E9FA9E9D9F5E344D5A9E4BCF6509A7F39789F515AB8F92DDBCBD414D940E93";
static const char *SM2_GX_HEX =
    "32C4AE2C1F1981195F9904466A39C9948FE30BBFF2660BE1715A4589334C74C7";
static const char *SM2_GY_HEX =
    "BC3736A2F4F6779C59BDCEE36B692153D0A9877CC62A474002DF32E52139F0A0";

static struct {
  int ready;
  struct bn_mod p;
  struct bn_mod n;
  bn one_mont; // R mod p
  bn a_mont, b_mont, gx_mont, gy_mont;
  uchar a_be[32], b_be[32], gx_be[32], gy_be[32];
} SM2C;

struct sm2_jpt {
  bn x, y, z; // Jacobian 坐标，域元素均为 Montgomery 表示；z=0 表示无穷远
};

struct sm2_apt {
  bn x, y; // 仿射坐标，Montgomery 表示
  int inf;
};

// ---------------- 256 位整数基础 ----------------

static void
bn_zero(bn *r)
{
  int i;

  for (i = 0; i < 8; i++)
    r->w[i] = 0;
}

static void
bn_set_u32(bn *r, uint32 v)
{
  bn_zero(r);
  r->w[0] = v;
}

static int
bn_is_zero(const bn *a)
{
  int i;

  for (i = 0; i < 8; i++)
    if (a->w[i] != 0)
      return 0;
  return 1;
}

static int
bn_cmp(const bn *a, const bn *b)
{
  int i;

  for (i = 7; i >= 0; i--) {
    if (a->w[i] < b->w[i])
      return -1;
    if (a->w[i] > b->w[i])
      return 1;
  }
  return 0;
}

static uint32
bn_add_raw(bn *r, const bn *a, const bn *b)
{
  uint64 carry = 0;
  uint64 s;
  int i;

  for (i = 0; i < 8; i++) {
    s = (uint64)a->w[i] + b->w[i] + carry;
    r->w[i] = (uint32)s;
    carry = s >> 32;
  }
  return (uint32)carry;
}

static uint32
bn_sub_raw(bn *r, const bn *a, const bn *b)
{
  uint64 borrow = 0, av, bv;
  int i;

  for (i = 0; i < 8; i++) {
    av = a->w[i];
    bv = (uint64)b->w[i] + borrow;
    if (av < bv) {
      r->w[i] = (uint32)(av - bv);
      borrow = 1;
    } else {
      r->w[i] = (uint32)(av - bv);
      borrow = 0;
    }
  }
  return (uint32)borrow;
}

// 常时间辅助：mask 全 1 表示条件成立
static uint32
ct_mask_zero32(uint32 x)
{
  return (uint32)(((x | (0U - x)) >> 31) - 1U);
}

static uint32
bn_ct_zero_mask(const bn *a)
{
  uint32 d = 0;
  int i;

  for (i = 0; i < 8; i++)
    d |= a->w[i];
  return ct_mask_zero32(d);
}

static uint32
bn_ct_eq_mask(const bn *a, const bn *b)
{
  uint32 d = 0;
  int i;

  for (i = 0; i < 8; i++)
    d |= a->w[i] ^ b->w[i];
  return ct_mask_zero32(d);
}

static void
bn_select(bn *r, const bn *a, const bn *b, uint32 mask)
{
  int i;

  for (i = 0; i < 8; i++)
    r->w[i] = (a->w[i] & mask) | (b->w[i] & ~mask);
}

static void
bn_add_small(bn *r, uint32 v)
{
  uint64 c = (uint64)r->w[0] + v;
  int i;

  r->w[0] = (uint32)c;
  for (i = 1; i < 8; i++) {
    c = (c >> 32) + r->w[i];
    r->w[i] = (uint32)c;
  }
}

static void
bn_from_be(bn *r, const uchar *p)
{
  int i;

  for (i = 0; i < 8; i++)
    r->w[i] = sec_get_be32(p + 4 * (7 - i));
}

static void
bn_to_be(uchar *p, const bn *a)
{
  int i;

  for (i = 0; i < 8; i++)
    sec_put_be32(p + 4 * i, a->w[7 - i]);
}

static int
hexval(int c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static void
parse_hex_bn(bn *r, const char *hex)
{
  uchar b[32];
  int i;

  for (i = 0; i < 32; i++)
    b[i] = (uchar)((hexval(hex[2 * i]) << 4) | hexval(hex[2 * i + 1]));
  bn_from_be(r, b);
}

// ---------------- 模运算 ----------------

static void
mod_add(bn *r, const bn *a, const bn *b, const struct bn_mod *m)
{
  bn s, d;
  uint32 carry, borrow, cond;

  carry = bn_add_raw(&s, a, b);
  borrow = bn_sub_raw(&d, &s, &m->m);
  cond = (~ct_mask_zero32(carry)) | ct_mask_zero32(borrow);
  bn_select(r, &d, &s, cond);
}

static void
mod_sub(bn *r, const bn *a, const bn *b, const struct bn_mod *m)
{
  bn d, sum;
  uint32 borrow, mask;

  borrow = bn_sub_raw(&d, a, b);
  bn_add_raw(&sum, &d, &m->m);
  mask = ~ct_mask_zero32(borrow);
  bn_select(r, &sum, &d, mask);
}

// Montgomery 乘法：r = a * b * R^{-1} mod m，R = 2^256（8 个 32 位 limb）。
static void
mont_mul(bn *r, const bn *a, const bn *b, const struct bn_mod *mod)
{
  uint32 t[20];
  uint64 carry, cur;
  int i, j;
  bn res;

  for (i = 0; i < 20; i++)
    t[i] = 0;

  // t = a * b (512 bit)
  for (i = 0; i < 8; i++) {
    carry = 0;
    for (j = 0; j < 8; j++) {
      cur = (uint64)t[i + j] + (uint64)a->w[i] * b->w[j] + carry;
      t[i + j] = (uint32)cur;
      carry = cur >> 32;
    }
    for (j = i + 8; carry; j++) {
      cur = (uint64)t[j] + carry;
      t[j] = (uint32)cur;
      carry = cur >> 32;
    }
  }

  // Montgomery 约简
  for (i = 0; i < 8; i++) {
    uint32 u = t[i] * mod->n0inv;

    carry = 0;
    for (j = 0; j < 8; j++) {
      cur = (uint64)t[i + j] + (uint64)u * mod->m.w[j] + carry;
      t[i + j] = (uint32)cur;
      carry = cur >> 32;
    }
    for (j = i + 8; carry; j++) {
      cur = (uint64)t[j] + carry;
      t[j] = (uint32)cur;
      carry = cur >> 32;
    }
  }

  for (i = 0; i < 8; i++)
    res.w[i] = t[i + 8];
  if (t[16] || bn_cmp(&res, &mod->m) >= 0)
    bn_sub_raw(&res, &res, &mod->m);
  *r = res;

  for (i = 0; i < 20; i++)
    t[i] = 0;
}

static void
mod_init(struct bn_mod *ctx, const bn *m)
{
  uint32 inv = 1;
  bn r;
  int i;

  ctx->m = *m;
  for (i = 0; i < 5; i++)
    inv *= (uint32)(2 - m->w[0] * inv);
  ctx->n0inv = (uint32)(0 - inv);

  bn_set_u32(&r, 1);
  for (i = 0; i < 512; i++)
    mod_add(&r, &r, &r, ctx);
  ctx->r2 = r;
}

static void
to_mont(bn *r, const bn *a, const struct bn_mod *ctx)
{
  mont_mul(r, a, &ctx->r2, ctx);
}

static void
from_mont(bn *r, const bn *a, const struct bn_mod *ctx)
{
  bn one;

  bn_set_u32(&one, 1);
  mont_mul(r, a, &one, ctx);
}

static void
mod_mul_normal(bn *r, const bn *a, const bn *b, const struct bn_mod *ctx)
{
  bn am, bm, p, one;

  to_mont(&am, a, ctx);
  to_mont(&bm, b, ctx);
  mont_mul(&p, &am, &bm, ctx);
  bn_set_u32(&one, 1);
  mont_mul(r, &p, &one, ctx);
}

// ---------------- 域运算（mod p，Montgomery 表示） ----------------

static void
f_add(bn *r, const bn *a, const bn *b)
{
  mod_add(r, a, b, &SM2C.p);
}

static void
f_sub(bn *r, const bn *a, const bn *b)
{
  mod_sub(r, a, b, &SM2C.p);
}

static void
f_mul(bn *r, const bn *a, const bn *b)
{
  mont_mul(r, a, b, &SM2C.p);
}

static void
f_inv(bn *r, const bn *a)
{
  bn exp, res, base;
  int i;

  exp = SM2C.p.m;
  exp.w[0] -= 2; // p - 2
  bn_set_u32(&res, 1);
  to_mont(&res, &res, &SM2C.p);
  base = *a;
  for (i = 0; i < 256; i++) {
    if ((exp.w[i / 32] >> (i % 32)) & 1)
      mont_mul(&res, &res, &base, &SM2C.p);
    mont_mul(&base, &base, &base, &SM2C.p);
  }
  *r = res;
}

static void
sm2_init(void)
{
  bn p, n, a, b, gx, gy, one;

  if (SM2C.ready)
    return;
  parse_hex_bn(&p, SM2_P_HEX);
  parse_hex_bn(&n, SM2_N_HEX);
  parse_hex_bn(&a, SM2_A_HEX);
  parse_hex_bn(&b, SM2_B_HEX);
  parse_hex_bn(&gx, SM2_GX_HEX);
  parse_hex_bn(&gy, SM2_GY_HEX);

  mod_init(&SM2C.p, &p);
  mod_init(&SM2C.n, &n);

  to_mont(&SM2C.a_mont, &a, &SM2C.p);
  to_mont(&SM2C.b_mont, &b, &SM2C.p);
  to_mont(&SM2C.gx_mont, &gx, &SM2C.p);
  to_mont(&SM2C.gy_mont, &gy, &SM2C.p);
  bn_set_u32(&one, 1);
  to_mont(&SM2C.one_mont, &one, &SM2C.p);

  bn_to_be(SM2C.a_be, &a);
  bn_to_be(SM2C.b_be, &b);
  bn_to_be(SM2C.gx_be, &gx);
  bn_to_be(SM2C.gy_be, &gy);
  SM2C.ready = 1;
}

// ---------------- 椭圆曲线点运算 ----------------

static void
jdbl(struct sm2_jpt *r, const struct sm2_jpt *a)
{
  bn yy, yyyy, zz, zzzz, s, m, t, x3, y3, z3, tmp;

  // 不做分支：无穷远点 (0,0,0) 代入公式自然得到 (0,0,0)；
  // y=0 的 2 阶点在 a=-3 公式下也会得到 Z3=0 的无穷远点。
  f_mul(&yy, &a->y, &a->y);       // Y^2
  f_mul(&yyyy, &yy, &yy);         // Y^4
  f_mul(&zz, &a->z, &a->z);       // Z^2
  f_mul(&zzzz, &zz, &zz);         // Z^4
  f_mul(&t, &a->x, &yy);          // X Y^2
  f_add(&s, &t, &t);
  f_add(&s, &s, &s);              // S = 4 X Y^2
  f_mul(&t, &a->x, &a->x);        // X^2
  f_sub(&t, &t, &zzzz);           // X^2 - Z^4
  f_add(&m, &t, &t);
  f_add(&m, &m, &t);              // M = 3(X^2 - Z^4) (a = -3)
  f_mul(&t, &m, &m);              // M^2
  f_sub(&x3, &t, &s);
  f_sub(&x3, &x3, &s);            // X3 = M^2 - 2S
  f_sub(&t, &s, &x3);
  f_mul(&t, &m, &t);
  f_add(&tmp, &yyyy, &yyyy);
  f_add(&tmp, &tmp, &tmp);
  f_add(&tmp, &tmp, &tmp);        // 8 Y^4
  f_sub(&y3, &t, &tmp);           // Y3 = M(S - X3) - 8 Y^4
  f_mul(&t, &a->y, &a->z);
  f_add(&z3, &t, &t);             // Z3 = 2 Y Z
  r->x = x3;
  r->y = y3;
  r->z = z3;
}

static void
jpt_select(struct sm2_jpt *r, const struct sm2_jpt *a, const struct sm2_jpt *b,
           uint32 mask)
{
  bn_select(&r->x, &a->x, &b->x, mask);
  bn_select(&r->y, &a->y, &b->y, mask);
  bn_select(&r->z, &a->z, &b->z, mask);
}

static void
jadd(struct sm2_jpt *r, const struct sm2_jpt *p, const struct sm2_jpt *q)
{
  bn z1z1, z2z2, u1, u2, s1, s2, h, hh, hhh, rr, v, x3, y3, z3, t;
  struct sm2_jpt addres, dblres, tmp;
  uint32 pinf, qinf, same;

  f_mul(&z1z1, &p->z, &p->z);
  f_mul(&z2z2, &q->z, &q->z);
  f_mul(&u1, &p->x, &z2z2);
  f_mul(&u2, &q->x, &z1z1);
  f_mul(&t, &q->z, &z2z2);
  f_mul(&s1, &p->y, &t);
  f_mul(&t, &p->z, &z1z1);
  f_mul(&s2, &q->y, &t);
  // 在 s1 被改写前计算“同一点”掩码；所有分支最终都用掩码选择代替。
  same = bn_ct_eq_mask(&u1, &u2) & bn_ct_eq_mask(&s1, &s2);
  f_sub(&h, &u2, &u1);
  f_sub(&rr, &s2, &s1);
  f_mul(&hh, &h, &h);
  f_mul(&hhh, &h, &hh);
  f_mul(&v, &u1, &hh);
  f_mul(&t, &rr, &rr);
  f_sub(&x3, &t, &hhh);
  f_add(&t, &v, &v);
  f_sub(&x3, &x3, &t);              // X3 = R^2 - H^3 - 2V
  f_sub(&t, &v, &x3);
  f_mul(&t, &rr, &t);
  f_mul(&s1, &s1, &hhh);
  f_sub(&y3, &t, &s1);              // Y3 = R(V - X3) - S1 H^3
  f_mul(&t, &p->z, &q->z);
  f_mul(&z3, &h, &t);               // Z3 = H Z1 Z2
  addres.x = x3;
  addres.y = y3;
  addres.z = z3;

  jdbl(&dblres, p);
  pinf = bn_ct_zero_mask(&p->z);
  qinf = bn_ct_zero_mask(&q->z);
  jpt_select(&tmp, &dblres, &addres, same);
  jpt_select(&tmp, q, &tmp, pinf);
  jpt_select(r, p, &tmp, qinf);
}

// 标量乘：out = k * (px, py)，坐标均为 Montgomery 表示；仿射点的 Z=1。
static void
scalar_mul(struct sm2_jpt *out, const bn *k, const bn *px, const bn *py)
{
  struct sm2_jpt base, res, sum;
  uint32 bit, mask;
  int i;

  base.x = *px;
  base.y = *py;
  base.z = SM2C.one_mont;
  bn_zero(&res.x);
  bn_zero(&res.y);
  bn_zero(&res.z);
  for (i = 255; i >= 0; i--) {
    // double-and-add-always：每轮都执行倍点与点加，再用掩码按标量位选择。
    jdbl(&res, &res);
    jadd(&sum, &res, &base);
    bit = (k->w[i / 32] >> (i % 32)) & 1U;
    mask = 0U - bit;
    jpt_select(&res, &sum, &res, mask);
  }
  *out = res;
}

static int
jpt_to_affine(struct sm2_apt *out, const struct sm2_jpt *p)
{
  bn zi, zi2, zi3;

  if (bn_is_zero(&p->z)) {
    out->inf = 1;
    return -1;
  }
  f_inv(&zi, &p->z);
  f_mul(&zi2, &zi, &zi);
  f_mul(&zi3, &zi2, &zi);
  f_mul(&out->x, &p->x, &zi2);
  f_mul(&out->y, &p->y, &zi3);
  out->inf = 0;
  return 0;
}

static int
decode_pub(struct sm2_apt *out, const uchar pub[SEC_SM2_PUB_LEN])
{
  bn x, y, xx, yy, x3, ax, rhs, zero;

  if (pub[0] != 0x04)
    return -1;
  bn_from_be(&x, pub + 1);
  bn_from_be(&y, pub + 33);
  if (bn_cmp(&x, &SM2C.p.m) >= 0 || bn_cmp(&y, &SM2C.p.m) >= 0)
    return -1;
  bn_zero(&zero);
  if (bn_cmp(&x, &zero) == 0 && bn_cmp(&y, &zero) == 0)
    return -1;
  to_mont(&x, &x, &SM2C.p);
  to_mont(&y, &y, &SM2C.p);
  f_mul(&yy, &y, &y);
  f_mul(&xx, &x, &x);
  f_mul(&x3, &xx, &x);
  f_mul(&ax, &SM2C.a_mont, &x);
  f_add(&rhs, &x3, &ax);
  f_add(&rhs, &rhs, &SM2C.b_mont);
  if (bn_cmp(&yy, &rhs) != 0)
    return -1;
  out->x = x;
  out->y = y;
  out->inf = 0;
  return 0;
}

// ---------------- SM2 签名/验签 ----------------

static void
compute_e(const uchar pub_x[32], const uchar pub_y[32], const uchar *msg,
          uint msglen, uchar e[32])
{
  static const uchar id[16] = { '1', '2', '3', '4', '5', '6', '7', '8',
                                '1', '2', '3', '4', '5', '6', '7', '8' };
  uchar entl[2] = { 0x00, 0x80 }; // ENTL: ID 长度 16 字节 = 128 bit
  struct sm3_ctx sc;
  uchar za[32];

  sm3_init(&sc);
  sm3_update(&sc, entl, 2);
  sm3_update(&sc, id, 16);
  sm3_update(&sc, SM2C.a_be, 32);
  sm3_update(&sc, SM2C.b_be, 32);
  sm3_update(&sc, SM2C.gx_be, 32);
  sm3_update(&sc, SM2C.gy_be, 32);
  sm3_update(&sc, pub_x, 32);
  sm3_update(&sc, pub_y, 32);
  sm3_final(&sc, za);

  sm3_init(&sc);
  sm3_update(&sc, za, 32);
  sm3_update(&sc, msg, msglen);
  sm3_final(&sc, e);
  sec_zero(za, sizeof(za));
}

int
sm2_pub_from_priv(const uchar priv[SEC_SM2_PRIV_LEN],
                  uchar pub[SEC_SM2_PUB_LEN])
{
  bn d, nx, ny;
  struct sm2_jpt jp;
  struct sm2_apt ap;

  sm2_init();
  bn_from_be(&d, priv);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0)
    return -1;
  scalar_mul(&jp, &d, &SM2C.gx_mont, &SM2C.gy_mont);
  if (jpt_to_affine(&ap, &jp) != 0)
    return -1;
  from_mont(&nx, &ap.x, &SM2C.p);
  from_mont(&ny, &ap.y, &SM2C.p);
  pub[0] = 0x04;
  bn_to_be(pub + 1, &nx);
  bn_to_be(pub + 33, &ny);
  return 0;
}

int
sm2_keygen_from_seed(const uchar seed[32], uchar priv[SEC_SM2_PRIV_LEN],
                     uchar pub[SEC_SM2_PUB_LEN])
{
  struct sm3_ctx sc;
  uchar h[32];
  bn d;

  sm2_init();
  sm3_init(&sc);
  sm3_update(&sc, (const uchar *)"xv6-sm2-key", 11);
  sm3_update(&sc, seed, 32);
  sm3_final(&sc, h);
  bn_from_be(&d, h);
  if (bn_cmp(&d, &SM2C.n.m) >= 0)
    bn_sub_raw(&d, &d, &SM2C.n.m);
  if (bn_is_zero(&d))
    bn_set_u32(&d, 1);
  bn_to_be(priv, &d);
  sec_zero(h, sizeof(h));
  return sm2_pub_from_priv(priv, pub);
}

int
sm2_sign(const uchar priv[SEC_SM2_PRIV_LEN], const uchar *msg, uint msglen,
         const uchar rand32[32], uchar sig[SEC_SM2_SIG_LEN])
{
  bn d, e, k, x1, r, s, t, inv, one, n1;
  struct sm2_jpt jp;
  struct sm2_apt ap;
  uchar pub[SEC_SM2_PUB_LEN], e_bytes[32], h[32], hdata[33];
  int ctr;

  sm2_init();
  bn_from_be(&d, priv);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0)
    return -1;
  if (sm2_pub_from_priv(priv, pub) != 0)
    return -1;
  compute_e(pub + 1, pub + 33, msg, msglen, e_bytes);
  bn_from_be(&e, e_bytes);
  if (bn_cmp(&e, &SM2C.n.m) >= 0)
    bn_sub_raw(&e, &e, &SM2C.n.m);

  n1 = SM2C.n.m;
  n1.w[0] -= 1; // n - 1

  for (ctr = 0; ctr < 256; ctr++) {
    sec_copy(hdata, e_bytes, 32);
    hdata[32] = (uchar)ctr;
    hmac_sm3(rand32, 32, hdata, 33, h);
    bn_from_be(&k, h);
    if (bn_cmp(&k, &n1) >= 0)
      bn_sub_raw(&k, &k, &n1);
    bn_add_small(&k, 1); // k in [1, n-1]

    scalar_mul(&jp, &k, &SM2C.gx_mont, &SM2C.gy_mont);
    if (jpt_to_affine(&ap, &jp) != 0)
      continue;
    from_mont(&x1, &ap.x, &SM2C.p);
    if (bn_cmp(&x1, &SM2C.n.m) >= 0)
      bn_sub_raw(&x1, &x1, &SM2C.n.m);
    mod_add(&r, &e, &x1, &SM2C.n);
    if (bn_is_zero(&r))
      continue;
    mod_add(&t, &r, &k, &SM2C.n);
    if (bn_is_zero(&t))
      continue; // r + k == n

    bn_set_u32(&one, 1);
    mod_add(&t, &one, &d, &SM2C.n); // 1 + d
    if (bn_is_zero(&t))
      return -1;
    {
      bn exp, res, base;
      int i;
      exp = SM2C.n.m;
      exp.w[0] -= 2;
      bn_set_u32(&res, 1);
      base = t;
      for (i = 0; i < 256; i++) {
        if ((exp.w[i / 32] >> (i % 32)) & 1)
          mod_mul_normal(&res, &res, &base, &SM2C.n);
        mod_mul_normal(&base, &base, &base, &SM2C.n);
      }
      inv = res;
    }
    mod_mul_normal(&t, &r, &d, &SM2C.n); // r*d
    mod_sub(&t, &k, &t, &SM2C.n);      // k - r*d
    mod_mul_normal(&s, &inv, &t, &SM2C.n); // s
    if (bn_is_zero(&s))
      continue;
    bn_to_be(sig, &r);
    bn_to_be(sig + 32, &s);
    sec_zero(h, sizeof(h));
    sec_zero(e_bytes, sizeof(e_bytes));
    return 0;
  }
  return -1;
}

int
sm2_verify(const uchar pub[SEC_SM2_PUB_LEN], const uchar *msg, uint msglen,
           const uchar sig[SEC_SM2_SIG_LEN])
{
  bn r, s, e, t, x1, rr;
  uchar e_bytes[32];
  struct sm2_apt pubpt, ap;
  struct sm2_jpt p1, p2, sum;

  sm2_init();
  if (decode_pub(&pubpt, pub) != 0)
    return -1;
  bn_from_be(&r, sig);
  bn_from_be(&s, sig + 32);
  if (bn_is_zero(&r) || bn_is_zero(&s) ||
      bn_cmp(&r, &SM2C.n.m) >= 0 || bn_cmp(&s, &SM2C.n.m) >= 0)
    return -1;
  compute_e(pub + 1, pub + 33, msg, msglen, e_bytes);
  bn_from_be(&e, e_bytes);
  if (bn_cmp(&e, &SM2C.n.m) >= 0)
    bn_sub_raw(&e, &e, &SM2C.n.m);
  mod_add(&t, &r, &s, &SM2C.n);
  if (bn_is_zero(&t))
    return -1;
  scalar_mul(&p1, &s, &SM2C.gx_mont, &SM2C.gy_mont);
  scalar_mul(&p2, &t, &pubpt.x, &pubpt.y);
  jadd(&sum, &p1, &p2);
  if (jpt_to_affine(&ap, &sum) != 0)
    return -1;
  from_mont(&x1, &ap.x, &SM2C.p);
  if (bn_cmp(&x1, &SM2C.n.m) >= 0)
    bn_sub_raw(&x1, &x1, &SM2C.n.m);
  mod_add(&rr, &e, &x1, &SM2C.n);
  return bn_cmp(&rr, &r) == 0 ? 0 : -1;
}

int
sm2_ecdh(const uchar priv[SEC_SM2_PRIV_LEN],
         const uchar pub[SEC_SM2_PUB_LEN], uchar shared[32])
{
  bn d, sx;
  struct sm2_apt pubpt, r;
  struct sm2_jpt jp;

  sm2_init();
  bn_from_be(&d, priv);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0)
    return -1;
  if (decode_pub(&pubpt, pub) != 0)
    return -1;
  scalar_mul(&jp, &d, &pubpt.x, &pubpt.y);
  if (jpt_to_affine(&r, &jp) != 0)
    return -1;
  from_mont(&sx, &r.x, &SM2C.p);
  bn_to_be(shared, &sx);
  return 0;
}

// ---------------- SM2 公钥加密/解密（GB/T 32918.4） ----------------

static void
sm2_derive_enc_k(const uchar rand32[32], uchar ctr, bn *k)
{
  uchar data[12], h[32];
  bn n1;

  sec_copy(data, "xv6-sm2-enc", 11);
  data[11] = ctr;
  hmac_sm3(rand32, 32, data, 12, h);
  bn_from_be(k, h);
  n1 = SM2C.n.m;
  n1.w[0] -= 1;
  if (bn_cmp(k, &n1) >= 0)
    bn_sub_raw(k, k, &n1);
  bn_add_small(k, 1);
  sec_zero(h, sizeof(h));
}

static int
sm2_kdf(const uchar *z, uint zlen, uchar *out, uint outlen)
{
  struct sm3_ctx sc;
  uchar ct[4], h[32];
  uint off = 0, n, i;
  uint32 counter = 1;
  int allzero = 1;

  while (off < outlen) {
    sec_put_be32(ct, counter++);
    sm3_init(&sc);
    sm3_update(&sc, z, zlen);
    sm3_update(&sc, ct, 4);
    sm3_final(&sc, h);
    n = outlen - off;
    if (n > 32)
      n = 32;
    sec_copy(out + off, h, n);
    off += n;
  }
  for (i = 0; i < outlen; i++) {
    if (out[i] != 0) {
      allzero = 0;
      break;
    }
  }
  sec_zero(h, sizeof(h));
  if (outlen == 0)
    return 0;
  return allzero ? -1 : 0;
}

int
sm2_encrypt(const uchar pub[SEC_SM2_PUB_LEN], const uchar *msg, uint msglen,
            const uchar rand32[32], uchar *out, uint maxout, uint *outlen)
{
  struct sm2_apt pubpt, ap, sp;
  struct sm2_jpt jp;
  bn k, x1, y1, x2, y2;
  uchar x2b[32], y2b[32], z[64], c3[32];
  struct sm3_ctx sc;
  uint i;
  int ctr;

  sm2_init();
  if (pub == 0 || msg == 0 || rand32 == 0 || out == 0 || outlen == 0)
    return -1;
  if (msglen == 0 || msglen > maxout - 97 || maxout < 97)
    return -1;
  if (decode_pub(&pubpt, pub) != 0)
    return -1;

  for (ctr = 0; ctr < 256; ctr++) {
    sm2_derive_enc_k(rand32, (uchar)ctr, &k);
    scalar_mul(&jp, &k, &SM2C.gx_mont, &SM2C.gy_mont);
    if (jpt_to_affine(&ap, &jp) != 0)
      continue;
    from_mont(&x1, &ap.x, &SM2C.p);
    from_mont(&y1, &ap.y, &SM2C.p);

    scalar_mul(&jp, &k, &pubpt.x, &pubpt.y);
    if (jpt_to_affine(&sp, &jp) != 0)
      continue;
    from_mont(&x2, &sp.x, &SM2C.p);
    from_mont(&y2, &sp.y, &SM2C.p);
    bn_to_be(x2b, &x2);
    bn_to_be(y2b, &y2);
    sec_copy(z, x2b, 32);
    sec_copy(z + 32, y2b, 32);

    // KDF 全 0 时按规范换一个 k
    if (sm2_kdf(z, sizeof(z), out + 97, msglen) != 0)
      continue;
    for (i = 0; i < msglen; i++)
      out[97 + i] = (uchar)(msg[i] ^ out[97 + i]);

    sm3_init(&sc);
    sm3_update(&sc, x2b, 32);
    sm3_update(&sc, msg, msglen);
    sm3_update(&sc, y2b, 32);
    sm3_final(&sc, c3);

    out[0] = 0x04;
    bn_to_be(out + 1, &x1);
    bn_to_be(out + 33, &y1);
    sec_copy(out + 65, c3, 32);
    *outlen = 97 + msglen;
    sec_zero(c3, sizeof(c3));
    sec_zero(z, sizeof(z));
    return 0;
  }
  return -1;
}

int
sm2_decrypt(const uchar priv[SEC_SM2_PRIV_LEN], const uchar *ct, uint ctlen,
            uchar *msg, uint maxmsg, uint *msglen)
{
  struct sm2_apt c1pt, sp;
  struct sm2_jpt jp;
  bn d, x2, y2;
  uchar x2b[32], y2b[32], z[64], c3[32];
  struct sm3_ctx sc;
  uint len, i;

  sm2_init();
  if (priv == 0 || ct == 0 || msg == 0 || msglen == 0)
    return -1;
  if (ctlen < 97 || ct[0] != 0x04)
    return -1;
  if (ctlen - 97 > maxmsg)
    return -1;
  len = ctlen - 97;
  bn_from_be(&d, priv);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0)
    return -1;
  if (decode_pub(&c1pt, ct) != 0)
    return -1;

  scalar_mul(&jp, &d, &c1pt.x, &c1pt.y);
  if (jpt_to_affine(&sp, &jp) != 0)
    return -1;
  from_mont(&x2, &sp.x, &SM2C.p);
  from_mont(&y2, &sp.y, &SM2C.p);
  bn_to_be(x2b, &x2);
  bn_to_be(y2b, &y2);
  sec_copy(z, x2b, 32);
  sec_copy(z + 32, y2b, 32);

  if (sm2_kdf(z, sizeof(z), msg, len) != 0)
    return -1;
  for (i = 0; i < len; i++)
    msg[i] = (uchar)(msg[i] ^ ct[97 + i]);

  sm3_init(&sc);
  sm3_update(&sc, x2b, 32);
  sm3_update(&sc, msg, len);
  sm3_update(&sc, y2b, 32);
  sm3_final(&sc, c3);
  if (sec_diff(c3, ct + 65, 32) != 0) {
    for (i = 0; i < len; i++)
      msg[i] = 0;
    sec_zero(c3, sizeof(c3));
    return -1;
  }
  *msglen = len;
  sec_zero(c3, sizeof(c3));
  sec_zero(z, sizeof(z));
  return 0;
}

// ---------------- SM2 密钥交换协议（GM/T 0003.3 / GB/T 32918.3） ----------------

static void
sm2_calc_za(const uchar *id, uint idlen, const uchar pub[SEC_SM2_PUB_LEN],
            uchar za[SEC_SM3_LEN])
{
  uchar entl[2];
  struct sm3_ctx sc;
  uint bits = idlen * 8;

  sm2_init();
  entl[0] = (uchar)(bits >> 8);
  entl[1] = (uchar)bits;
  sm3_init(&sc);
  sm3_update(&sc, entl, 2);
  if (idlen > 0)
    sm3_update(&sc, id, idlen);
  sm3_update(&sc, SM2C.a_be, 32);
  sm3_update(&sc, SM2C.b_be, 32);
  sm3_update(&sc, SM2C.gx_be, 32);
  sm3_update(&sc, SM2C.gy_be, 32);
  sm3_update(&sc, pub + 1, 32);
  sm3_update(&sc, pub + 33, 32);
  sm3_final(&sc, za);
}

// xbar = 2^w + (x & (2^w - 1)), w = 127；大端 32 字节表示。
static void
sm2_xbar(const uchar x[32], uchar xb[32])
{
  sec_zero(xb, 32);
  xb[16] = (uchar)((x[16] & 0x7f) | 0x80);
  sec_copy(xb + 17, x + 17, 15);
}

int
sm2_kex_pub(const uchar rand[SEC_SM2_PRIV_LEN],
            uchar R[SEC_SM2_PUB_LEN])
{
  return sm2_pub_from_priv(rand, R);
}

int
sm2_kex_A(const uchar dA[SEC_SM2_PRIV_LEN],
          const uchar rA[SEC_SM2_PRIV_LEN], const uchar pubB[SEC_SM2_PUB_LEN],
          const uchar RB[SEC_SM2_PUB_LEN], const uchar *SB,
          const uchar *idA, uint idAlen, const uchar *idB, uint idBlen,
          uchar *key, uint klen, uchar SA[SEC_SM3_LEN])
{
  // 用户栈只有 4KB，标量乘/点运算本身还要占用栈帧，这些工作变量放静态区。
  static uchar pubA[SEC_SM2_PUB_LEN], ZA[SEC_SM3_LEN], ZB[SEC_SM3_LEN];
  static uchar x1b[32], y1b[32], x2b[32], y2b[32], xUb[32], yUb[32];
  static uchar xbar1[32], xbar2[32], z[128], inner[SEC_SM3_LEN];
  static uchar sbexp[SEC_SM3_LEN], prefix;
  static struct sm2_apt pb, rb, sumaff, uaff;
  static struct sm2_jpt jp, pbj, sumj;
  static bn d, r, t, xbar_bn, nx, ny;
  struct sm3_ctx sc;
  int rv = -1;

  sm2_init();
  if (dA == 0 || rA == 0 || pubB == 0 || RB == 0 || key == 0 ||
      klen == 0 || klen > 64 || SA == 0)
    return -1;
  if (sm2_pub_from_priv(dA, pubA) != 0)
    return -1;
  if (decode_pub(&pb, pubB) != 0 || decode_pub(&rb, RB) != 0)
    return -1;
  bn_from_be(&d, dA);
  bn_from_be(&r, rA);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0 ||
      bn_is_zero(&r) || bn_cmp(&r, &SM2C.n.m) >= 0)
    return -1;

  // RA = rA*G，提取 x1,y1（RA 字节串由发起方另行发送，这里只需其坐标）
  scalar_mul(&jp, &r, &SM2C.gx_mont, &SM2C.gy_mont);
  if (jpt_to_affine(&sumaff, &jp) != 0)
    return -1;
  from_mont(&nx, &sumaff.x, &SM2C.p);
  from_mont(&ny, &sumaff.y, &SM2C.p);
  bn_to_be(x1b, &nx);
  bn_to_be(y1b, &ny);

  // x2,y2 from RB
  from_mont(&nx, &rb.x, &SM2C.p);
  from_mont(&ny, &rb.y, &SM2C.p);
  bn_to_be(x2b, &nx);
  bn_to_be(y2b, &ny);
  sm2_xbar(x1b, xbar1);
  sm2_xbar(x2b, xbar2);

  // tA = (dA + x1bar*rA) mod n
  bn_from_be(&xbar_bn, xbar1);
  mod_mul_normal(&t, &xbar_bn, &r, &SM2C.n);
  mod_add(&t, &t, &d, &SM2C.n);
  if (bn_is_zero(&t))
    return -1;

  // U = [tA](PB + [x2bar]RB)
  bn_from_be(&xbar_bn, xbar2);
  scalar_mul(&jp, &xbar_bn, &rb.x, &rb.y);
  pbj.x = pb.x;
  pbj.y = pb.y;
  pbj.z = SM2C.one_mont;
  jadd(&sumj, &pbj, &jp);
  if (jpt_to_affine(&sumaff, &sumj) != 0)
    return -1;
  scalar_mul(&jp, &t, &sumaff.x, &sumaff.y);
  if (jpt_to_affine(&uaff, &jp) != 0)
    return -1;
  from_mont(&nx, &uaff.x, &SM2C.p);
  from_mont(&ny, &uaff.y, &SM2C.p);
  bn_to_be(xUb, &nx);
  bn_to_be(yUb, &ny);

  sm2_calc_za(idA, idAlen, pubA, ZA);
  sm2_calc_za(idB, idBlen, pubB, ZB);
  sec_copy(z, xUb, 32);
  sec_copy(z + 32, yUb, 32);
  sec_copy(z + 64, ZA, 32);
  sec_copy(z + 96, ZB, 32);
  if (sm2_kdf(z, sizeof(z), key, klen) != 0)
    goto out;

  sm3_init(&sc);
  sm3_update(&sc, xUb, 32);
  sm3_update(&sc, ZA, 32);
  sm3_update(&sc, ZB, 32);
  sm3_update(&sc, x1b, 32);
  sm3_update(&sc, y1b, 32);
  sm3_update(&sc, x2b, 32);
  sm3_update(&sc, y2b, 32);
  sm3_final(&sc, inner);

  prefix = 0x02;
  sm3_init(&sc);
  sm3_update(&sc, &prefix, 1);
  sm3_update(&sc, yUb, 32);
  sm3_update(&sc, inner, 32);
  sm3_final(&sc, sbexp);
  if (SB != 0 && sec_diff(sbexp, SB, 32) != 0)
    goto out;

  prefix = 0x03;
  sm3_init(&sc);
  sm3_update(&sc, &prefix, 1);
  sm3_update(&sc, yUb, 32);
  sm3_update(&sc, inner, 32);
  sm3_final(&sc, SA);
  rv = 0;
out:
  if (rv != 0 && key != 0)
    sec_zero(key, klen);
  sec_zero(z, sizeof(z));
  sec_zero(ZA, sizeof(ZA));
  sec_zero(ZB, sizeof(ZB));
  sec_zero(inner, sizeof(inner));
  sec_zero(sbexp, sizeof(sbexp));
  return rv;
}

int
sm2_kex_B(const uchar dB[SEC_SM2_PRIV_LEN],
          const uchar rB[SEC_SM2_PRIV_LEN], const uchar pubA[SEC_SM2_PUB_LEN],
          const uchar RA[SEC_SM2_PUB_LEN],
          const uchar *idA, uint idAlen, const uchar *idB, uint idBlen,
          uchar *key, uint klen, uchar RB[SEC_SM2_PUB_LEN],
          uchar SB[SEC_SM3_LEN], uchar SA_expect[SEC_SM3_LEN])
{
  static uchar pubB[SEC_SM2_PUB_LEN], ZA[SEC_SM3_LEN], ZB[SEC_SM3_LEN];
  static uchar x1b[32], y1b[32], x2b[32], y2b[32], xVb[32], yVb[32];
  static uchar xbar1[32], xbar2[32], z[128], inner[SEC_SM3_LEN], prefix;
  static struct sm2_apt pa, ra, sumaff, vaff;
  static struct sm2_jpt jp, paj, sumj;
  static bn d, r, t, xbar_bn, nx, ny;
  struct sm3_ctx sc;
  int rv = -1;

  sm2_init();
  if (dB == 0 || rB == 0 || pubA == 0 || RA == 0 || key == 0 ||
      klen == 0 || klen > 64 || RB == 0 || SB == 0 || SA_expect == 0)
    return -1;
  if (sm2_pub_from_priv(dB, pubB) != 0)
    return -1;
  if (decode_pub(&pa, pubA) != 0 || decode_pub(&ra, RA) != 0)
    return -1;
  bn_from_be(&d, dB);
  bn_from_be(&r, rB);
  if (bn_is_zero(&d) || bn_cmp(&d, &SM2C.n.m) >= 0 ||
      bn_is_zero(&r) || bn_cmp(&r, &SM2C.n.m) >= 0)
    return -1;

  // RB = rB*G
  scalar_mul(&jp, &r, &SM2C.gx_mont, &SM2C.gy_mont);
  if (jpt_to_affine(&sumaff, &jp) != 0)
    return -1;
  from_mont(&nx, &sumaff.x, &SM2C.p);
  from_mont(&ny, &sumaff.y, &SM2C.p);
  bn_to_be(x2b, &nx);
  bn_to_be(y2b, &ny);
  RB[0] = 0x04;
  sec_copy(RB + 1, x2b, 32);
  sec_copy(RB + 33, y2b, 32);

  // x1,y1 from RA
  from_mont(&nx, &ra.x, &SM2C.p);
  from_mont(&ny, &ra.y, &SM2C.p);
  bn_to_be(x1b, &nx);
  bn_to_be(y1b, &ny);
  sm2_xbar(x1b, xbar1);
  sm2_xbar(x2b, xbar2);

  // tB = (dB + x2bar*rB) mod n
  bn_from_be(&xbar_bn, xbar2);
  mod_mul_normal(&t, &xbar_bn, &r, &SM2C.n);
  mod_add(&t, &t, &d, &SM2C.n);
  if (bn_is_zero(&t))
    return -1;

  // V = [tB](PA + [x1bar]RA)
  bn_from_be(&xbar_bn, xbar1);
  scalar_mul(&jp, &xbar_bn, &ra.x, &ra.y);
  paj.x = pa.x;
  paj.y = pa.y;
  paj.z = SM2C.one_mont;
  jadd(&sumj, &paj, &jp);
  if (jpt_to_affine(&sumaff, &sumj) != 0)
    return -1;
  scalar_mul(&jp, &t, &sumaff.x, &sumaff.y);
  if (jpt_to_affine(&vaff, &jp) != 0)
    return -1;
  from_mont(&nx, &vaff.x, &SM2C.p);
  from_mont(&ny, &vaff.y, &SM2C.p);
  bn_to_be(xVb, &nx);
  bn_to_be(yVb, &ny);

  sm2_calc_za(idA, idAlen, pubA, ZA);
  sm2_calc_za(idB, idBlen, pubB, ZB);
  sec_copy(z, xVb, 32);
  sec_copy(z + 32, yVb, 32);
  sec_copy(z + 64, ZA, 32);
  sec_copy(z + 96, ZB, 32);
  if (sm2_kdf(z, sizeof(z), key, klen) != 0)
    goto out;

  sm3_init(&sc);
  sm3_update(&sc, xVb, 32);
  sm3_update(&sc, ZA, 32);
  sm3_update(&sc, ZB, 32);
  sm3_update(&sc, x1b, 32);
  sm3_update(&sc, y1b, 32);
  sm3_update(&sc, x2b, 32);
  sm3_update(&sc, y2b, 32);
  sm3_final(&sc, inner);

  prefix = 0x02;
  sm3_init(&sc);
  sm3_update(&sc, &prefix, 1);
  sm3_update(&sc, yVb, 32);
  sm3_update(&sc, inner, 32);
  sm3_final(&sc, SB);

  prefix = 0x03;
  sm3_init(&sc);
  sm3_update(&sc, &prefix, 1);
  sm3_update(&sc, yVb, 32);
  sm3_update(&sc, inner, 32);
  sm3_final(&sc, SA_expect);
  rv = 0;
out:
  if (rv != 0 && key != 0)
    sec_zero(key, klen);
  sec_zero(z, sizeof(z));
  sec_zero(ZA, sizeof(ZA));
  sec_zero(ZB, sizeof(ZB));
  sec_zero(inner, sizeof(inner));
  return rv;
}
