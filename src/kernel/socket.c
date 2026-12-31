// SPDX-License-Identifier: BSD-2-Clause
//
// socket 层：UDP 走队列，TCP 转给 tcb。两者共用 struct file 的 FD_SOCK。
#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "proc.h"
#include "net.h"
#include "socket.h"
#include "tcp.h"
#include "ksm4.h"

#define NSOCK 256
#define SOCKQ 8

// 内核安全 socket（socksec）：在 TCP 之上提供与用户态 libsec 兼容的
// 记录层（SM4-GCM，记录头 type/version/len + ciphertext + tag，nonce=iv||seq）。
// 密钥由用户在完成 SM2/PSK 握手后通过 socksec 系统调用装入。
#define KSEC_MAX_PLAIN 1024
#define KSEC_MAX_REC (4 + KSEC_MAX_PLAIN + 16)
#define KSEC_TX_CHUNK 960 // 4+960+16=980 <= TCP_MSS(1000)，单段可发完整记录
#define KSEC_HDR_LEN 4
#define KSEC_TAG_LEN 16
#define KSEC_NONCE_LEN 12
#define KSEC_CIPHER_SM4 0
#define KSEC_CIPHER_AES128 1
#define KSEC_CIPHER_CHACHA20 2

struct socksec {
  uchar txkey[32];
  uchar rxkey[32];
  uchar txiv[4];
  uchar rxiv[4];
  int cipher;
  uint64 txseq;
  uint64 rxseq;
  int rxlen;
  int rx_plain;
  int peer_closed;
  uchar rxbuf[KSEC_MAX_REC];
  uchar txbuf[KSEC_MAX_REC];
};

struct mbuf {
  struct mbuf *next;
  uint srcip;
  ushort sport;
  uint len;
  uchar data[1];
};

struct sock {
  int used;
  int proto; // 0 = UDP, 1 = TCP
  ushort lport;
  struct spinlock lock;
  struct mbuf *head;
  struct mbuf *tail;
  int count;
  struct tcb *tcb;
  int reuse;  // SO_REUSEADDR / SO_REUSEPORT
  uint rip;   // UDP 对端地址
  ushort rport; // UDP 对端端口
  uint64 seq;   // allocation order, for choosing the newest UDP listener
  struct socksec *sec; // 非 0 表示 TCP 记录层加密已启用
};

static struct sock socks[NSOCK];
static uint64 sockseq;

int tcp_accept_ready(struct tcb *t);
int tcp_writable(struct tcb *t);
int tcp_port_used(ushort port);
ushort tcp_peer_port(struct tcb *t);
uint tcp_peer_ip(struct tcb *t);

static void
ksec_put64(uchar *p, uint64 v)
{
  net_put32(p, (uint32)(v >> 32));
  net_put32(p + 4, (uint32)v);
}

static int
ksec_aead_encrypt(struct socksec *k, const uchar *nonce, const uchar *aad,
                  uint alen, const uchar *pt, uint ptlen, uchar *ct,
                  uchar *tag)
{
  switch (k->cipher) {
  case KSEC_CIPHER_SM4:
    return sm4_gcm_encrypt(k->txkey, nonce, aad, alen, pt, ptlen, ct, tag);
  case KSEC_CIPHER_AES128:
    return aes128_gcm_encrypt(k->txkey, nonce, aad, alen, pt, ptlen, ct, tag);
  case KSEC_CIPHER_CHACHA20:
    return chacha20_poly1305_encrypt(k->txkey, nonce, aad, alen, pt, ptlen,
                                     ct, tag);
  default:
    return -1;
  }
}

static int
ksec_aead_decrypt(struct socksec *k, const uchar *nonce, const uchar *aad,
                  uint alen, const uchar *ct, uint ctlen, const uchar *tag,
                  uchar *pt)
{
  switch (k->cipher) {
  case KSEC_CIPHER_SM4:
    return sm4_gcm_decrypt(k->rxkey, nonce, aad, alen, ct, ctlen, tag, pt);
  case KSEC_CIPHER_AES128:
    return aes128_gcm_decrypt(k->rxkey, nonce, aad, alen, ct, ctlen, tag, pt);
  case KSEC_CIPHER_CHACHA20:
    return chacha20_poly1305_decrypt(k->rxkey, nonce, aad, alen, ct, ctlen,
                                     tag, pt);
  default:
    return -1;
  }
}

int
sock_sec_enable(struct sock *s, const uchar *params, int len)
{
  struct socksec *k;

  if (s == 0 || params == 0 || s->proto != 1 || s->tcb == 0)
    return -1;
  if (len != 40 && len != 76)
    return -1;
  if (sizeof(struct socksec) > PGSIZE)
    return -1;
  k = (struct socksec *)kalloc();
  if (k == 0)
    return -1;
  memset(k, 0, sizeof(*k));
  acquire(&s->lock);
  if (s->sec != 0) {
    release(&s->lock);
    kfree(k);
    return -1;
  }
  if (len == 40) {
    k->cipher = KSEC_CIPHER_SM4;
    memmove(k->txkey, params, 16);
    memmove(k->rxkey, params + 16, 16);
    memmove(k->txiv, params + 32, 4);
    memmove(k->rxiv, params + 36, 4);
  } else {
    uint32 c = (uint32)params[0] | ((uint32)params[1] << 8) |
               ((uint32)params[2] << 16) | ((uint32)params[3] << 24);
    if (c > 2) {
      release(&s->lock);
      kfree(k);
      return -1;
    }
    k->cipher = (int)c;
    memmove(k->txkey, params + 4, 32);
    memmove(k->rxkey, params + 36, 32);
    memmove(k->txiv, params + 68, 4);
    memmove(k->rxiv, params + 72, 4);
  }
  s->sec = k;
  release(&s->lock);
  return 0;
}

static int
sock_sec_write(struct sock *s, uint64 addr, int n, int nonblock)
{
  struct socksec *k = s->sec;
  uchar nonce[12];
  uint off = 0, chunk;
  int r;

  if (k == 0 || n <= 0)
    return -1;
  while (off < (uint)n) {
    chunk = (uint)n - off;
    if (chunk > KSEC_TX_CHUNK)
      chunk = KSEC_TX_CHUNK;
    if (copyin(myproc()->pagetable, (char *)(k->txbuf + 4), addr + off,
               chunk) < 0)
      return off > 0 ? (int)off : -1;
    k->txbuf[0] = 1; // APP
    k->txbuf[1] = 1; // version
    net_put16(k->txbuf + 2, chunk);
    memmove(nonce, k->txiv, 4);
    ksec_put64(nonce + 4, k->txseq);
    if (ksec_aead_encrypt(k, nonce, k->txbuf, 4, k->txbuf + 4, chunk,
                          k->txbuf + 4, k->txbuf + 4 + chunk) != 0)
      return off > 0 ? (int)off : -1;
    r = tcp_send(s->tcb, k->txbuf, 4 + chunk + 16, nonblock);
    if (r < 0)
      return off > 0 ? (int)off : r;
    if (r != (int)(4 + chunk + 16))
      return -1;
    k->txseq++;
    off += chunk;
    if (nonblock)
      break;
  }
  return (int)off;
}

static int
sock_sec_read(struct sock *s, uint64 addr, int n, int nonblock)
{
  struct socksec *k = s->sec;
  uchar nonce[12];
  uchar type;
  int m, r, need, len;

  if (k == 0 || n <= 0)
    return -1;
  for (;;) {
    if (k->rx_plain && k->rxlen > 0) {
      m = k->rxlen < n ? k->rxlen : n;
      if (copyout(myproc()->pagetable, addr, (char *)k->rxbuf, m) < 0)
        return -1;
      k->rxlen -= m;
      if (k->rxlen > 0)
        memmove(k->rxbuf, k->rxbuf + m, k->rxlen);
      else
        k->rx_plain = 0;
      return m;
    }
    if (k->rx_plain && k->rxlen == 0)
      k->rx_plain = 0;
    if (k->peer_closed)
      return 0;

    if (k->rxlen < 4) {
      need = 4;
    } else {
      if (k->rxbuf[1] != 1)
        return -1;
      type = k->rxbuf[0];
      if (type != 1 && type != 2)
        return -1;
      len = net_be16(k->rxbuf + 2);
      if (len > KSEC_MAX_PLAIN)
        return -1;
      need = 4 + len + 16;
    }
    r = tcp_recv(s->tcb, k->rxbuf + k->rxlen, need - k->rxlen, nonblock);
    if (r < 0)
      return r;
    if (r == 0) {
      if (k->rxlen == 0) {
        k->peer_closed = 1;
        return 0;
      }
      return -1;
    }
    k->rxlen += r;
    if (k->rxlen < 4)
      continue;
    if (k->rxbuf[1] != 1)
      return -1;
    type = k->rxbuf[0];
    if (type != 1 && type != 2)
      return -1;
    len = net_be16(k->rxbuf + 2);
    if (len > KSEC_MAX_PLAIN)
      return -1;
    need = 4 + len + 16;
    if (k->rxlen < need)
      continue;

    memmove(nonce, k->rxiv, 4);
    ksec_put64(nonce + 4, k->rxseq);
    if (ksec_aead_decrypt(k, nonce, k->rxbuf, 4, k->rxbuf + 4, len,
                          k->rxbuf + 4 + len, k->rxbuf + 4) != 0)
      return -1;
    k->rxseq++;
    k->rxlen = 0;
    if (type == 2) {
      if (len != 0)
        return -1;
      k->peer_closed = 1;
      return 0;
    }
    k->rxlen = len;
    memmove(k->rxbuf, k->rxbuf + 4, len);
    k->rx_plain = 1;
  }
}

static void
sock_reset(struct sock *s)
{
  initlock(&s->lock, "sock");
  s->used = 1;
  s->head = s->tail = 0;
  s->count = 0;
  s->lport = 0;
  s->reuse = 0;
  s->tcb = 0;
  s->rip = 0;
  s->rport = 0;
  s->sec = 0;
}

struct sock *
sock_alloc(int proto)
{
  int i;

  for (i = 0; i < NSOCK; i++) {
    if (!socks[i].used) {
      sock_reset(&socks[i]);
      socks[i].seq = ++sockseq;
      socks[i].proto = proto;
      if (proto == 1) {
        socks[i].tcb = tcp_alloc();
        if (socks[i].tcb == 0) {
          socks[i].used = 0;
          return 0;
        }
      }
      return &socks[i];
    }
  }
  return 0;
}

void
sock_free(struct sock *s)
{
  struct mbuf *m;

  if (s == 0)
    return;
  acquire(&s->lock);
  while ((m = s->head) != 0) {
    s->head = m->next;
    kfree((void *)m);
  }
  s->tail = 0;
  s->count = 0;
  if (s->tcb) {
    if (s->sec != 0) {
      struct socksec *k = s->sec;
      uchar rec[KSEC_HDR_LEN + KSEC_TAG_LEN];
      uchar nonce[KSEC_NONCE_LEN];

      // 尽力发送 close_notify（记录头 4B + tag 16B）；非阻塞发送，单段即可放下。
      memset(rec, 0, sizeof(rec));
      rec[0] = 2; // close_notify
      rec[1] = 1;
      net_put16(rec + 2, 0);
      memmove(nonce, k->txiv, 4);
      ksec_put64(nonce + 4, k->txseq);
      ksec_aead_encrypt(k, nonce, rec, KSEC_HDR_LEN, 0, 0, rec + 4, rec + 4);
      if (tcp_send(s->tcb, rec, sizeof(rec), 1) == (int)sizeof(rec))
        k->txseq++;
    }
    tcp_close(s->tcb);
    tcp_orphan(s->tcb);
    tcp_free_if_closed(s->tcb);
    s->tcb = 0;
  }
  if (s->sec) {
    kfree(s->sec);
    s->sec = 0;
  }
  s->used = 0;
  release(&s->lock);
}

void
sock_shutdown(struct sock *s)
{
  if (s && s->tcb)
    tcp_close(s->tcb); // sends FIN; the socket remains open for reading
}

int
sock_bind(struct sock *s, ushort port)
{
  int i;

  if (s == 0)
    return -1;
  // TCP 的监听/已建立连接冲突由 tcp_bind 按 TCB 状态判断；这里只需检查
  // UDP 的数据报队列。iperf3 会在已有已建立连接的 5001 端口上再 bind/listen
  // 一个“数据流监听 socket”，套接字级检查会错误地拒绝它。
  if (s->proto == 0) {
    for (i = 0; i < NSOCK; i++)
      if (socks[i].used && &socks[i] != s && socks[i].lport == port &&
          socks[i].proto == s->proto && !(s->reuse && socks[i].reuse)) {
        return -1;
      }
  }
  s->lport = port;
  if (s->tcb)
    return tcp_bind(s->tcb, port, s->reuse);
  return 0;
}

void
sock_set_reuse(struct sock *s, int v)
{
  if (s)
    s->reuse = v ? 1 : 0;
}

uint
sock_peer_ip(struct sock *s)
{
  return s ? s->rip : 0;
}

ushort
sock_peer_port(struct sock *s)
{
  return s ? s->rport : 0;
}

int
sock_proto(struct sock *s)
{
  return s ? s->proto : 0;
}

ushort
sock_port(struct sock *s)
{
  return s ? s->lport : 0;
}

int
sock_deliver(ushort dport, uint srcip, ushort sport, uchar *data, uint len)
{
  int i;
  struct mbuf *m;
  struct sock *target = 0;
  uint64 bestseq = 0;

  for (i = 0; i < NSOCK; i++) {
    struct sock *s = &socks[i];

    if (!s->used || s->proto != 0 || s->lport != dport)
      continue;
    // A connected UDP socket owns only its 4-tuple.  iperf3 keeps one
    // connected data socket and opens a fresh listening socket on the same
    // port for the next parallel stream.  Prefer an exact connected match;
    // otherwise hand the packet to the newest unconnected listener.
    if (s->rport != 0) {
      if (s->rip == srcip && s->rport == sport) {
        target = s;
        break;
      }
      continue;
    }
    if (s->seq > bestseq) {
      bestseq = s->seq;
      target = s;
    }
  }
  if (target == 0)
    return -1;

  acquire(&target->lock);
  if (target->count >= SOCKQ) {
    release(&target->lock);
    return -1;
  }
  release(&target->lock);

  m = (struct mbuf *)kalloc();
  if (m == 0)
    return -1;
  m->next = 0;
  m->srcip = srcip;
  m->sport = sport;
  m->len = len;
  memmove(m->data, data, len);

  acquire(&target->lock);
  if (target->tail)
    target->tail->next = m;
  else
    target->head = m;
  target->tail = m;
  target->count++;
  release(&target->lock);

  wakeup(target);
  return 0;
}

int
sock_recv(struct sock *s, uchar *dst, uint maxlen, uint *srcip, ushort *sport,
          int nonblock)
{
  struct mbuf *m;
  uint n;

  if (s == 0)
    return -1;

  acquire(&s->lock);
  while (s->head == 0) {
    if (nonblock) {
      release(&s->lock);
      return -11; // -EAGAIN
    }
    if (sigpending()) {
      release(&s->lock);
      return -4; // -EINTR
    }
    sleep(s, &s->lock);
  }
  m = s->head;
  s->head = m->next;
  if (s->head == 0)
    s->tail = 0;
  s->count--;
  release(&s->lock);

  n = m->len < maxlen ? m->len : maxlen;
  memmove(dst, m->data, n);
  if (srcip)
    *srcip = m->srcip;
  if (sport)
    *sport = m->sport;
  kfree((void *)m);
  return n;
}

static ushort sock_eph_port(void);

int
sock_connect(struct sock *s, uint ip, ushort port)
{
  if (s == 0)
    return -1;
  if (s->tcb == 0) {
    // UDP：connect 只记录对端，后续 write 直接发过去
    s->rip = ip;
    s->rport = port;
    return 0;
  }
  // TCP：没 bind 过的 socket 本地端口是 0。若直接拿 0 去握手，两条连接会
  // 共用 lport=0，tcp_find 分不清谁是谁，第二条连接必然被 RST 掉。
  if (s->lport == 0) {
    ushort p = sock_eph_port();
    if (p == 0)
      return -1;
    if (tcp_bind(s->tcb, p, 0) < 0)
      return -1;
    s->lport = p;
  }
  // 记住对端地址：iperf3 建流后会 getpeername 校验，拿 0 端口会判失败
  s->rip = ip;
  s->rport = port;
  return tcp_connect(s->tcb, ip, port);
}

int
sock_listen(struct sock *s)
{
  if (s == 0 || s->tcb == 0)
    return -1;
  return tcp_listen(s->tcb);
}

struct sock *
sock_accept(struct sock *s)
{
  struct tcb *c;
  int i;

  if (s == 0 || s->tcb == 0)
    return 0;
  c = tcp_accept(s->tcb);
  if (c == 0)
    return 0;

  for (i = 0; i < NSOCK; i++) {
    if (!socks[i].used) {
      sock_reset(&socks[i]);
      socks[i].proto = 1;
      socks[i].tcb = c;
      socks[i].lport = s->lport;
      socks[i].rport = tcp_peer_port(c);
      socks[i].rip = tcp_peer_ip(c);
      return &socks[i];
    }
  }
  tcp_free(c);
  return 0;
}

// read/write 走 FD_SOCK 时用：TCP 是流，UDP 是数据报。
int
sock_read(struct sock *s, uint64 addr, int n, int nonblock)
{
  uchar *kbuf;
  int r;

  if (s == 0 || n <= 0)
    return -1;
  if (s->proto == 1 && s->sec != 0)
    return sock_sec_read(s, addr, n, nonblock);
  if (n > IP_REASM_MAX)
    n = IP_REASM_MAX; // stream reads may return short; callers loop
  kbuf = kalloc();
  if (kbuf == 0)
    return -1;
  net_loopback_poll();
  if (s->proto == 1)
    r = tcp_recv(s->tcb, kbuf, n, nonblock);
  else
    r = sock_recv(s, kbuf, n, 0, 0, nonblock);
  if (r < 0) {
    kfree(kbuf);
    return r;
  }
  if (copyout(myproc()->pagetable, addr, (char *)kbuf, r) < 0) {
    kfree(kbuf);
    return -1;
  }
  kfree(kbuf);
  return r;
}

static ushort
sock_eph_port(void)
{
  // 未 bind 的 UDP socket 首次发送时要自动分配本地端口，
  // 否则对端回包的目标端口是 0，永远投递不到客户端。
  for (ushort port = 32768; port < 60000; port++) {
    int used = tcp_port_used(port);
    for (int i = 0; i < NSOCK && !used; i++) {
      if (socks[i].used &&
          (socks[i].lport == port || socks[i].rport == port)) {
        used = 1;
        break;
      }
    }
    if (!used)
      return port;
  }
  return 0;
}

int
sock_write(struct sock *s, uint64 addr, int n, int nonblock)
{
  uchar *kbuf;
  int r, total = 0, chunk;

  if (s == 0 || n <= 0)
    return -1;
  if (s->proto != 1 && n > UDP_MAX_PAYLOAD)
    return -1;
  if (s->proto == 1 && s->sec != 0)
    return sock_sec_write(s, addr, n, nonblock);
  kbuf = kalloc();
  if (kbuf == 0)
    return -1;
  if (s->proto == 1) {
    while (total < n) {
      chunk = n - total;
      if (chunk > ETH_MTU)
        chunk = ETH_MTU;
      if (copyin(myproc()->pagetable, (char *)kbuf, addr + total, chunk) < 0) {
        kfree(kbuf);
        return total ? total : -1;
      }
      r = tcp_send(s->tcb, kbuf, chunk, nonblock);
      if (r < 0) {
        kfree(kbuf);
        return total ? total : r;
      }
      total += r;
      if (nonblock)
        break;
    }
    kfree(kbuf);
    net_loopback_poll();
    return total;
  } else {
    if (s->rport == 0) {
      kfree(kbuf);
      return -1;
    }
    if (s->lport == 0)
      s->lport = sock_eph_port();
    if (s->lport == 0) {
      kfree(kbuf);
      return -1;
    }
    if (copyin(myproc()->pagetable, (char *)kbuf, addr, n) < 0) {
      kfree(kbuf);
      return -1;
    }
    r = udp_send(s->lport, s->rip, s->rport, kbuf, n);
  }
  kfree(kbuf);
  net_loopback_poll();
  return r < 0 ? -1 : n;
}

// 供 select/poll 用
int


sock_readable(struct sock *s)
{
  int r;

  if (s == 0)
    return 0;
  if (s->tcb)
    return tcp_readable(s->tcb) || tcp_accept_ready(s->tcb);
  acquire(&s->lock);
  r = s->count > 0;
  release(&s->lock);
  return r;
}

int
sock_writable(struct sock *s)
{
  if (s == 0)
    return 0;
  if (s->tcb)
    return tcp_writable(s->tcb);
  return 1; // UDP sockets are writable once connected
}

// 网卡无关的队列注入：目前给 netlink 用（把合成好的应答塞进 socket 队列）。
int
sock_push(struct sock *s, uchar *data, uint len)
{
  struct mbuf *m;

  if (s == 0 || len > 2048)
    return -1;
  if (s->count >= SOCKQ)
    return -1;
  m = (struct mbuf *)kalloc();
  if (m == 0)
    return -1;
  m->next = 0;
  m->srcip = 0;
  m->sport = 0;
  m->len = len;
  memmove(m->data, data, len);
  acquire(&s->lock);
  if (s->tail)
    s->tail->next = m;
  else
    s->head = m;
  s->tail = m;
  s->count++;
  release(&s->lock);
  wakeup(s);
  return 0;
}
