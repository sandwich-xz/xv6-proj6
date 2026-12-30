// SPDX-License-Identifier: BSD-2-Clause
//
// 最小 TCP 实现。状态机够跑通握手/收发/挥手，重传按最朴素的超时重发。
#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "net.h"
#include "netdev.h"
#include "tcp.h"

#define TCP_MSS 1000
// tcb->rx is a single kalloc() page; the receive window advertised in
// tcp_send_seg() is 4096.  Keeping this at 8192 let tcp_input() write past
// the page and corrupt unrelated kernel memory under iperf traffic.
#define TCP_RXBUF 4096
#define TCP_NTcb 256
#define TCP_ACCEPTQ 16

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define T_CLOSED 0
#define T_LISTEN 1
#define T_SYN_SENT 2
#define T_SYN_RCVD 3
#define T_ESTAB 4
#define T_FIN_WAIT1 5
#define T_FIN_WAIT2 6
#define T_CLOSE_WAIT 7
#define T_LAST_ACK 8
#define T_TIME_WAIT 9

#define REXMIT_TICKS 10
#define MAX_TRIES 6
// TIME_WAIT 回收时间（tick 约 100ms）：RTT 极小、无 TIME_WAIT 重传需求的最小栈用
// 较短窗口，避免关闭后的连接 TCB 永久占住端口。
#define TCP_TIME_WAIT_TICKS 20

extern uint ticks;
extern struct spinlock net_tcptx_lock;

struct tcb {
  int used;
  int state;
  int orphan;  // owning socket closed; can be reclaimed in a terminal state
  int reuse;   // 允许同端口重复 bind/listen（SO_REUSEADDR）
  ushort lport;
  ushort rport;
  uint rip;

  uint iss;
  uint snd_nxt;
  uint snd_una;
  uint rcv_nxt;

  uchar *rx;
  uint rxlen;

  uchar *tx;
  uint txlen;
  uint txseq;
  int txflags;
  int tx_pending;
  int tx_time;
  int tx_tries;
  int fin_pending; // close() 等最后一个数据段 ACK 后再发送 FIN
  uint tw_time;    // 进入 TIME_WAIT 的 tick
  struct tcb *parent; // 监听者（子连接握手完成/失败时唤醒 accept）

  struct spinlock lock;

  struct tcb *acceptq[TCP_ACCEPTQ];
  int naq;
};

static struct tcb tcbs[TCP_NTcb];

static ushort
tcp_cksum(uchar *p, uint len, uint src, uint dst)
{
  uchar ph[12];
  uint sum = 0;
  uint i;

  net_put32(ph + 0, src);
  net_put32(ph + 4, dst);
  ph[8] = 0;
  ph[9] = 6;
  net_put16(ph + 10, len);

  for (i = 0; i + 1 < 12; i += 2)
    sum += (ph[i] << 8) | ph[i + 1];
  for (i = 0; i + 1 < len; i += 2)
    sum += (p[i] << 8) | p[i + 1];
  if (i < len)
    sum += p[i] << 8;
  while (sum >> 16)
    sum = (sum & 0xffff) + (sum >> 16);
  return (ushort)(~sum & 0xffff);
}

struct tcb *
tcp_alloc(void)
{
  int i, attempt;

  for (attempt = 0; attempt < 2; attempt++) {
    for (i = 0; i < TCP_NTcb; i++) {
      // Two harts can allocate a TCP connection concurrently (iperf -P 5).
      // Claim the slot atomically; a plain !used check lets both harts memset
      // and init the same tcb, then share/corrupt one connection.
      if (__sync_lock_test_and_set(&tcbs[i].used, 1) == 0) {
        struct tcb *t = &tcbs[i];

        // `used` is the first field; keep the atomic claim while clearing
        // the rest of the old tcb.
        memset((char *)t + sizeof(t->used), 0, sizeof(*t) - sizeof(t->used));
        initlock(&t->lock, "tcb");
        t->rx = (uchar *)kalloc();
        t->tx = (uchar *)kalloc();
        if (t->rx == 0 || t->tx == 0) {
          if (t->rx)
            kfree(t->rx);
          if (t->tx)
            kfree(t->tx);
          t->rx = t->tx = 0;
          __sync_lock_release(&t->used);
          return 0;
        }
        t->state = T_CLOSED;
        return t;
      }
    }
    // Table is full: reclaim connections whose socket is gone and whose
    // state no longer needs retransmission/FIN handling.
    if (attempt == 0) {
      for (i = 0; i < TCP_NTcb; i++) {
        struct tcb *t = &tcbs[i];
        if (t->used && t->orphan &&
            (t->state == T_CLOSED || t->state == T_TIME_WAIT))
          tcp_free(t);
      }
    }
  }
  return 0;
}

void
tcp_free(struct tcb *t)
{
  if (t == 0)
    return;
  acquire(&t->lock);
  t->state = T_CLOSED;
  t->used = 0;
  if (t->rx) {
    kfree(t->rx);
    t->rx = 0;
  }
  if (t->tx) {
    kfree(t->tx);
    t->tx = 0;
  }
  release(&t->lock);
}

void
tcp_orphan(struct tcb *t)
{
  if (t == 0)
    return;
  acquire(&t->lock);
  t->orphan = 1;
  release(&t->lock);
}

// 如果 close() 后 TCB 已经处于 CLOSED（如关闭监听 socket），立即释放槽位，
// 让端口可以马上重新 bind；仍处于挥手过程中的连接留给 tcp_timer 回收。
void
tcp_free_if_closed(struct tcb *t)
{
  if (t == 0)
    return;
  acquire(&t->lock);
  if (t->used && t->state == T_CLOSED) {
    t->used = 0;
    if (t->rx) {
      kfree(t->rx);
      t->rx = 0;
    }
    if (t->tx) {
      kfree(t->tx);
      t->tx = 0;
    }
  }
  release(&t->lock);
}

int
tcp_bind(struct tcb *t, ushort port, int reuse)
{
  int i;

  for (i = 0; i < TCP_NTcb; i++)
    if (tcbs[i].used && &tcbs[i] != t && tcbs[i].lport == port) {
      // 已关闭 socket 留下的挥手/TIME_WAIT 连接不应永久挡住服务重启。
      if (tcbs[i].orphan)
        continue;
      // A new listening socket with SO_REUSEADDR may share a port with an
      // established connection (iperf3 creates a second listener on 5001 for
      // its data stream).  Two listeners may share only if both set reuse.
      if (tcbs[i].state == T_LISTEN) {
        if (!(reuse && tcbs[i].reuse))
          return -1;
      } else if (!reuse) {
        return -1;
      }
    }
  t->lport = port;
  t->reuse = reuse ? 1 : 0;
  return 0;
}

static int
tcp_send_seg(struct tcb *t, uchar flags, uchar *data, uint len)
{
  static uchar pkt[ETH_MTU];
  uint seq = t->snd_nxt;
  int r;

  if (20 + len > ETH_MTU)
    return -1;
  acquire(&net_tcptx_lock);
  // Keep the payload for timer retransmissions.  Without this copy tcp_timer()
  // resent stale/uninitialized kalloc memory whenever a data segment or its
  // ACK was lost; under iperf PARALLEL_UDP/REVERSE_TCP that produced random
  // stalls and occasional multi-minute hangs.
  if (len > 0 && data)
    memmove(t->tx, data, len);

  net_put16(pkt + 0, t->lport);
  net_put16(pkt + 2, t->rport);
  net_put32(pkt + 4, seq);
  net_put32(pkt + 8, t->rcv_nxt);
  pkt[12] = (5 << 4);
  pkt[13] = flags;
  net_put16(pkt + 14, 4096);
  net_put16(pkt + 16, 0);
  net_put16(pkt + 18, 0);
  memmove(pkt + 20, data, len);
  net_put16(pkt + 16, tcp_cksum(pkt, 20 + len, (uint)NET_IP, t->rip));

  r = ip_send(t->rip, 6, pkt, 20 + len);
  release(&net_tcptx_lock);
  if (r < 0)
    return -1;

  t->snd_nxt += len;
  if (flags & (F_SYN | F_FIN))
    t->snd_nxt += 1;
  return 0;
}

static void
tcp_tx_track(struct tcb *t, uint len, uchar flags)
{
  t->txseq = t->snd_nxt - len - ((flags & (F_SYN | F_FIN)) ? 1 : 0);
  t->txlen = len;
  t->txflags = flags;
  t->tx_pending = 1;
  t->tx_time = ticks;
  t->tx_tries = 0;
}

int
tcp_connect(struct tcb *t, uint ip, ushort port)
{
  t->rip = ip;
  t->rport = port;
    t->iss = rng_u32();
  t->snd_nxt = t->iss;
  t->snd_una = t->iss;
  t->state = T_SYN_SENT;

  acquire(&t->lock);
  if (tcp_send_seg(t, F_SYN, 0, 0) < 0) {
    release(&t->lock);
    return -1;
  }
  tcp_tx_track(t, 0, F_SYN);
  while (t->state != T_ESTAB && t->state != T_CLOSED) {
    if (sigpending()) {
      release(&t->lock);
      return -1;
    }
    sleep(t, &t->lock);
  }
  release(&t->lock);
  return t->state == T_ESTAB ? 0 : -1;
}

int
tcp_listen(struct tcb *t)
{
  t->state = T_LISTEN;
  return 0;
}

// 监听 socket 的可读性 = 已完成握手的连接队列非空（accept 不会阻塞）
ushort
tcp_peer_port(struct tcb *t)
{
  return t ? t->rport : 0;
}

uint
tcp_peer_ip(struct tcb *t)
{
  return t ? t->rip : 0;
}

int
tcp_accept_ready(struct tcb *t)
{
  int i, r = 0;

  if (t == 0)
    return 0;
  acquire(&t->lock);
  if (t->state == T_LISTEN) {
    for (i = 0; i < t->naq; i++) {
      struct tcb *c = t->acceptq[i];
      if (c == 0)
        continue;
      acquire(&c->lock);
      if (c->state == T_ESTAB || c->state == T_CLOSE_WAIT)
        r = 1;
      release(&c->lock);
      if (r)
        break;
    }
  }
  release(&t->lock);
  return r;
}

struct tcb *
tcp_accept(struct tcb *t)
{
  struct tcb *c;
  int i, j, st;

  acquire(&t->lock);
  for (;;) {
    if (t->state != T_LISTEN) {
      release(&t->lock);
      return 0;
    }
    // 只有三次握手完成（T_ESTAB）的连接才交给 accept()；收到 SYN 就
    // 返回会让应用在 T_SYN_RCVD 状态 close()，从而发不出 FIN。
    for (i = 0; i < t->naq; i++) {
      c = t->acceptq[i];
      if (c == 0)
        continue;
      acquire(&c->lock);
      st = c->state;
      release(&c->lock);
      if (st == T_ESTAB || st == T_CLOSE_WAIT) {
        acquire(&c->lock);
        c->parent = 0;
        release(&c->lock);
        for (j = i + 1; j < t->naq; j++)
          t->acceptq[j - 1] = t->acceptq[j];
        t->naq--;
        release(&t->lock);
        return c;
      }
      if (st == T_CLOSED) {
        // 对端在等待 accept 期间复位/握手超时，清掉死连接继续等。
        for (j = i + 1; j < t->naq; j++)
          t->acceptq[j - 1] = t->acceptq[j];
        t->naq--;
        i--;
        c->parent = 0;
        tcp_orphan(c);
        tcp_free(c);
      }
    }
    if (sigpending()) {
      release(&t->lock);
      return 0;
    }
    sleep(t, &t->lock);
  }
}

// 等 ACK 期间也要把环回队列投递出去：否则停等发送只能等时钟中断，
// 环回吞吐会退化到几 KB/s（实测 8KB/1.49s）。放开锁再投递，避免重入死锁。
static void
tcp_wait_ack(struct tcb *t)
{
  while (t->tx_pending && t->state != T_CLOSED) {
    release(&t->lock);
    net_loopback_poll();
    acquire(&t->lock);
    if (!t->tx_pending || t->state == T_CLOSED)
      break;
    sleep(t, &t->lock);
  }
}

int
tcp_send(struct tcb *t, uchar *buf, uint len, int nonblock)
{
  uint off = 0;

  acquire(&t->lock);
  if (nonblock) {
    uint n;

    if (t->tx_pending || (t->state != T_ESTAB && t->state != T_CLOSE_WAIT)) {
      release(&t->lock);
      return t->state == T_CLOSED ? -1 : -11; // -EAGAIN
    }
    n = len;
    if (n > TCP_MSS)
      n = TCP_MSS;
    if (tcp_send_seg(t, F_ACK | F_PSH, buf, n) < 0) {
      release(&t->lock);
      return -1;
    }
    tcp_tx_track(t, n, F_ACK | F_PSH);
    release(&t->lock);
    return n;
  }
  while (off < len) {
    uint n = len - off;

    if (n > TCP_MSS)
      n = TCP_MSS;
    tcp_wait_ack(t);
    if (t->state == T_CLOSED) {
      release(&t->lock);
      return -1;
    }
    if (tcp_send_seg(t, F_ACK | F_PSH, buf + off, n) < 0) {
      release(&t->lock);
      return -1;
    }
    tcp_tx_track(t, n, F_ACK | F_PSH);
    tcp_wait_ack(t);
    if (t->state == T_CLOSED) {
      release(&t->lock);
      return -1;
    }
    off += n;
  }
  release(&t->lock);
  return len;
}

int
tcp_recv(struct tcb *t, uchar *buf, uint len, int nonblock)
{
  uint n;

  acquire(&t->lock);
  while (t->rxlen == 0 && t->state != T_CLOSE_WAIT && t->state != T_CLOSED &&
         t->state != T_TIME_WAIT) {
    if (nonblock) {
      release(&t->lock);
      return -11; // -EAGAIN
    }
    if (sigpending()) {
      release(&t->lock);
      return -4; // -EINTR
    }
    sleep(t, &t->lock);
  }
  if (t->rxlen == 0 && (t->state == T_CLOSED || t->state == T_CLOSE_WAIT ||
                        t->state == T_TIME_WAIT)) {
    release(&t->lock);
    return 0; // EOF after a clean FIN
  }
  n = t->rxlen < len ? t->rxlen : len;
  memmove(buf, t->rx, n);
  t->rxlen -= n;
  memmove(t->rx, t->rx + n, t->rxlen);
  release(&t->lock);
  return n;
}

void
tcp_close(struct tcb *t)
{
  acquire(&t->lock);
  if (t->state == T_ESTAB || t->state == T_CLOSE_WAIT) {
    if (t->tx_pending) {
      // 最后一个数据段还没收到 ACK。此时不能直接发送 FIN：tcp_tx_track
      // 会覆盖它的重传记录；万一末段（例如 iperf3 的最终控制消息）丢失，
      // 就再也无法重传，对端只收到 FIN 而返回 EOF。等 ACK 到达后，
      // tcp_ack_all() 再发 FIN。
      t->fin_pending = 1;
    } else {
      int est = (t->state == T_ESTAB);

      if (tcp_send_seg(t, F_FIN | F_ACK, 0, 0) == 0) {
        tcp_tx_track(t, 0, F_FIN | F_ACK);
        t->state = est ? T_FIN_WAIT1 : T_LAST_ACK;
      } else {
        t->state = T_CLOSED;
        wakeup(t);
      }
    }
  } else if (t->state == T_SYN_RCVD) {
    // 握手未完成就被关闭：没有 ESTAB 可挥手；通知监听者清掉子连接。
    t->tx_pending = 0;
    t->state = T_CLOSED;
    wakeup(t);
    if (t->parent)
      wakeup(t->parent);
  } else if (t->state == T_LISTEN) {
    int i;

    t->state = T_CLOSED;
    for (i = 0; i < t->naq; i++) {
      struct tcb *c = t->acceptq[i];
      if (c == 0)
        continue;
      acquire(&c->lock);
      c->state = T_CLOSED;
      c->tx_pending = 0;
      c->orphan = 1;
      c->parent = 0;
      wakeup(c);
      release(&c->lock);
      t->acceptq[i] = 0;
    }
    t->naq = 0;
  }
  release(&t->lock);
}

static struct tcb *
tcp_find(ushort lport, ushort rport, uint rip)
{
  int i;

  for (i = 0; i < TCP_NTcb; i++) {
    struct tcb *t = &tcbs[i];

    if (!t->used)
      continue;
    if (t->lport != lport)
      continue;
    if (t->state == T_LISTEN)
      continue;
    if (t->rport == rport && t->rip == rip)
      return t;
  }
  return 0;
}

static struct tcb *
tcp_listener(ushort lport)
{
  int i;

  // 同端口可能有多个监听者（iperf3 会为数据流再 bind/listen 一次 5001）。
  // Linux 上后绑定的那个接收新连接，这里同样从后往前找。
  for (i = TCP_NTcb - 1; i >= 0; i--)
    if (tcbs[i].used && tcbs[i].state == T_LISTEN && tcbs[i].lport == lport)
      return &tcbs[i];
  return 0;
}

static void
tcp_ack_all(struct tcb *t, uint ack)
{
  uint txend;

  if (ack > t->snd_una)
    t->snd_una = ack;
  txend = t->txseq + t->txlen + ((t->txflags & (F_SYN | F_FIN)) ? 1 : 0);
  if (t->tx_pending && ack >= txend) {
    t->tx_pending = 0;
    if (t->fin_pending) {
      t->fin_pending = 0;
      if (t->state == T_ESTAB || t->state == T_CLOSE_WAIT) {
        int est = (t->state == T_ESTAB);

        if (tcp_send_seg(t, F_FIN | F_ACK, 0, 0) == 0) {
          tcp_tx_track(t, 0, F_FIN | F_ACK);
          t->state = est ? T_FIN_WAIT1 : T_LAST_ACK;
        } else {
          t->state = T_CLOSED;
          wakeup(t);
        }
      }
    }
    wakeup(t);
  }
}

void
tcp_input(uchar *p, uint len, uchar *iphdr)
{
  ushort sport, dport, wnd;
  uint seq, ack, src;
  uchar flags;
  uint doff;
  struct tcb *t;
  uint datalen;

  if (len < 20)
    return;

  sport = net_be16(p + 0);
  dport = net_be16(p + 2);
  seq = net_be32(p + 4);
  ack = net_be32(p + 8);
  doff = (p[12] >> 4) * 4;
  flags = p[13];
  wnd = net_be16(p + 14);
  src = net_be32(iphdr + 12);
  (void)wnd;

  if (doff < 20 || len < doff)
    return;
  if (tcp_cksum(p, len, src, (uint)NET_IP) != 0)
    return;

  datalen = len - doff;

  t = tcp_find(dport, sport, src);
  if (t == 0) {
    struct tcb *l = tcp_listener(dport);

    if (l == 0)
      return;
    if (!(flags & F_SYN) || (flags & F_ACK))
      return;

    // A full accept queue must drop the SYN so the client retries later.
    // Previously we completed the handshake but silently left the child tcb
    // out of acceptq, so `iperf3 -P 5` connections could hang forever.
    acquire(&l->lock);
    if(l->naq >= TCP_ACCEPTQ){
      release(&l->lock);
      return;
    }
    release(&l->lock);

    t = tcp_alloc();
    if (t == 0)
      return;

    acquire(&l->lock);
    if(l->naq >= TCP_ACCEPTQ){
      release(&l->lock);
      tcp_free(t);
      return;
    }
    t->lport = dport;
    t->rip = src;
    t->rport = sport;
    t->rcv_nxt = seq + 1;
    t->iss = rng_u32();
    t->snd_nxt = t->iss;
    t->snd_una = t->iss;
    t->state = T_SYN_RCVD;
    t->parent = l;

    acquire(&t->lock);
    tcp_send_seg(t, F_SYN | F_ACK, 0, 0);
    tcp_tx_track(t, 0, F_SYN | F_ACK);
    release(&t->lock);

    if (l->naq < TCP_ACCEPTQ)
      l->acceptq[l->naq++] = t;
    wakeup(l);
    release(&l->lock);
    return;
  }

  acquire(&t->lock);

  if (t->state == T_SYN_SENT) {
    if ((flags & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == t->snd_nxt) {
      t->rcv_nxt = seq + 1;
      t->snd_una = ack;
      t->tx_pending = 0;
      t->state = T_ESTAB;
      tcp_send_seg(t, F_ACK, 0, 0);
      wakeup(t);
    }
    release(&t->lock);
    return;
  }

  if (flags & F_ACK)
    tcp_ack_all(t, ack);

  // Server-side accepted sockets start in SYN_RCVD.  The third handshake
  // packet is a plain ACK (no SYN), so this transition must not require SYN.
  if (t->state == T_SYN_RCVD && (flags & F_ACK) && ack == t->snd_nxt) {
    t->state = T_ESTAB;
    wakeup(t);
    if (t->parent)
      wakeup(t->parent);
  }

  if (flags & F_RST) {
    t->state = T_CLOSED;
    wakeup(t);
    if (t->parent)
      wakeup(t->parent);
    release(&t->lock);
    return;
  }

  if ((flags & F_SYN) && t->state == T_SYN_RCVD) {
    if (ack == t->snd_nxt) {
      t->state = T_ESTAB;
      wakeup(t);
    }
    release(&t->lock);
    return;
  }

  if (datalen > 0) {
    // 只接收完整落在 rcv_nxt 且能全部放进接收缓冲的数据。缓冲不够时
    // 拒绝整段并保持 rcv_nxt 不变，让发送方重传；不能截断后仍把
    // rcv_nxt 前进 datalen（会永久丢失尾部数据并回 ACK 让对端停止重传）。
    if (seq == t->rcv_nxt && t->rxlen + datalen <= TCP_RXBUF) {
      memmove(t->rx + t->rxlen, p + doff, datalen);
      t->rxlen += datalen;
      t->rcv_nxt += datalen;
      wakeup(t);
    }
  }

  if (flags & F_FIN) {
    // FIN 只有正好落在当前 rcv_nxt 才算有效。丢失的末段会让 FIN 的序号
    // 超前；若此时直接进入 CLOSE_WAIT，tcp_recv 会先返回 EOF，应用就
    // 拿不到仍在重传路径上的最后一条数据（iperf3 的最终结果）。
    if (seq + datalen == t->rcv_nxt) {
      t->rcv_nxt += 1;
      if (t->state == T_ESTAB)
        t->state = T_CLOSE_WAIT;
      else if (t->state == T_FIN_WAIT1 || t->state == T_FIN_WAIT2) {
        t->state = T_TIME_WAIT;
        t->tw_time = ticks;
      }
      wakeup(t);
    }
  }

  if (datalen > 0 || (flags & F_FIN)) {
    tcp_send_seg(t, F_ACK, 0, 0); // 回 ACK；若数据/FIN 被拒绝，对端会重传
  }

  if (t->tx_pending == 0) {
    if (t->state == T_FIN_WAIT1) {
      t->state = T_FIN_WAIT2;
    } else if (t->state == T_LAST_ACK) {
      t->state = T_CLOSED;
      wakeup(t);
    }
  }

  release(&t->lock);
}

void
tcp_timer(void)
{
  int i;

  for (i = 0; i < TCP_NTcb; i++) {
    struct tcb *t = &tcbs[i];
    int free_it = 0;

    acquire(&t->lock);
    if (!t->used) {
      release(&t->lock);
      continue;
    }
    if (t->tx_pending && (uint)(ticks - t->tx_time) >= REXMIT_TICKS) {
      if (++t->tx_tries > MAX_TRIES) {
        if (t->fin_pending &&
            (t->state == T_ESTAB || t->state == T_CLOSE_WAIT)) {
          // 最后数据段重传耗尽：尽量在数据之后补发一次 FIN
          int est = (t->state == T_ESTAB);

          t->fin_pending = 0;
          t->tx_pending = 0;
          t->snd_nxt = t->txseq + t->txlen;
          if (tcp_send_seg(t, F_FIN | F_ACK, 0, 0) == 0) {
            tcp_tx_track(t, 0, F_FIN | F_ACK);
            t->state = est ? T_FIN_WAIT1 : T_LAST_ACK;
          } else {
            t->state = T_CLOSED;
            wakeup(t);
          }
        } else {
          t->tx_pending = 0;
          t->state = T_CLOSED;
          wakeup(t);
        }
      } else {
        t->tx_time = ticks;
        t->snd_nxt = t->txseq;
        tcp_send_seg(t, t->txflags, t->tx, t->txlen);
      }
    }
    if (t->state == T_CLOSED && t->orphan) {
      free_it = 1;
    } else if (t->state == T_TIME_WAIT &&
               (uint)(ticks - t->tw_time) >= TCP_TIME_WAIT_TICKS) {
      free_it = 1;
    } else if (t->state == T_CLOSED && t->parent) {
      wakeup(t->parent);
    }
    release(&t->lock);
    if (free_it)
      tcp_free(t);
  }
}

// 供 select/poll 用：socket 上是否有可读事件（新连接或已收到的数据）
int
tcp_readable(struct tcb *t)
{
  int r;

  if (t == 0)
    return 0;
  acquire(&t->lock);
  r = (t->rxlen > 0) || (t->state == T_CLOSE_WAIT) ||
      (t->state == T_CLOSED) || (t->state == T_TIME_WAIT);
  release(&t->lock);
  return r;
}

int
tcp_writable(struct tcb *t)
{
  int r;

  if (t == 0)
    return 0;
  acquire(&t->lock);
  r = (t->state == T_ESTAB || t->state == T_CLOSE_WAIT) && !t->tx_pending;
  release(&t->lock);
  return r;
}

int
tcp_port_used(ushort port)
{
  int i;

  for (i = 0; i < TCP_NTcb; i++)
    if (tcbs[i].used &&
        (tcbs[i].lport == port || tcbs[i].rport == port))
      return 1;
  return 0;
}
