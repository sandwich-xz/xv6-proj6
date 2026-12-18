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

#define NSOCK 16
#define SOCKQ 8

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
};

static struct sock socks[NSOCK];

int tcp_accept_ready(struct tcb *t);
ushort tcp_peer_port(struct tcb *t);
uint tcp_peer_ip(struct tcb *t);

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
}

struct sock *
sock_alloc(int proto)
{
  int i;

  for (i = 0; i < NSOCK; i++) {
    if (!socks[i].used) {
      sock_reset(&socks[i]);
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
    tcp_close(s->tcb);
    s->tcb = 0;
  }
  s->used = 0;
  release(&s->lock);
}

int
sock_bind(struct sock *s, ushort port)
{
  int i;

  if (s == 0)
    return -1;
  // TCP 与 UDP 的端口空间相互独立：只有同协议才检查冲突
  for (i = 0; i < NSOCK; i++)
    if (socks[i].used && &socks[i] != s && socks[i].lport == port &&
        socks[i].proto == s->proto && !(s->reuse && socks[i].reuse)) {
      return -1;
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

  for (i = 0; i < NSOCK; i++) {
    struct sock *s = &socks[i];

    if (!s->used || s->proto != 0 || s->lport != dport)
      continue;

    acquire(&s->lock);
    if (s->count >= SOCKQ) {
      release(&s->lock);
      return -1;
    }
    release(&s->lock);

    m = (struct mbuf *)kalloc();
    if (m == 0)
      return -1;
    m->next = 0;
    m->srcip = srcip;
    m->sport = sport;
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
  return -1;
}

int
sock_recv(struct sock *s, uchar *dst, uint maxlen, uint *srcip, ushort *sport)
{
  struct mbuf *m;
  uint n;

  if (s == 0)
    return -1;

  acquire(&s->lock);
  while (s->head == 0)
    sleep(s, &s->lock);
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
sock_read(struct sock *s, uint64 addr, int n)
{
  static uchar kbuf[ETH_MTU];
  int r;

  if (s == 0 || n <= 0 || n > ETH_MTU)
    return -1;
  net_loopback_poll();
  if (s->proto == 1)
    r = tcp_recv(s->tcb, kbuf, n);
  else
    r = sock_recv(s, kbuf, n, 0, 0);
  if (r < 0)
    return -1;
  if (copyout(myproc()->pagetable, addr, (char *)kbuf, r) < 0)
    return -1;
  return r;
}

static ushort
sock_eph_port(void)
{
  // 未 bind 的 UDP socket 首次发送时要自动分配本地端口，
  // 否则对端回包的目标端口是 0，永远投递不到客户端。
  for (ushort port = 32768; port < 60000; port++) {
    int used = 0;
    for (int i = 0; i < NSOCK; i++) {
      if (socks[i].used && socks[i].lport == port) {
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
sock_write(struct sock *s, uint64 addr, int n)
{
  static uchar kbuf[ETH_MTU];
  int r;

  if (s == 0 || n <= 0 || n > ETH_MTU)
    return -1;
  if (copyin(myproc()->pagetable, (char *)kbuf, addr, n) < 0)
    return -1;
  if (s->proto == 1) {
    r = tcp_send(s->tcb, kbuf, n);
  } else {
    if (s->rport == 0)
      return -1;
    if (s->lport == 0)
      s->lport = sock_eph_port();
    r = udp_send(s->lport, s->rip, s->rport, kbuf, n);
  }
  net_loopback_poll();
  return r;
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
