// SPDX-License-Identifier: BSD-2-Clause
//
// P23 传输层修复自测：
//   [1] 同端口 TCP 回显连续两轮（监听 TCB 释放 + 二次 bind/listen + close/FIN）
//   [2] 客户端 write 后 close：服务端 read 先拿到数据，再拿到 EOF(0)（不是 -4）
//   [3] UDP 环回 1472/4000/4068 字节大载荷逐字节校验（IP 分片/重组）
//   [4] 冷 ARP：connect 到未解析地址不再瞬时返回 -1（阻塞等待 SYN 超时）
//   udpecho 模式：监听 UDP 7777，供宿主机发起 1458/1459/1472/2000/4068 字节回显测试
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

#define LOCAL_IP 0x0a00020f // 10.0.2.15
#define COLD_IP 0x0a000203  // 10.0.2.3（启动时不在 ARP 表）

static char ubuf[4096];
static char utx[4068];

static int
tcp_round(int port, int round)
{
  int ls, fd, pid, st, n;
  char b[16];

  ls = socket(2, 1, 0);
  if (ls < 0) {
    printf("nettest2: tcp%d socket fail\n", round);
    return -1;
  }
  if (bind(ls, port) < 0) {
    printf("nettest2: tcp%d bind fail\n", round);
    close(ls);
    return -1;
  }
  if (listen(ls) < 0) {
    printf("nettest2: tcp%d listen fail\n", round);
    close(ls);
    return -1;
  }

  pid = fork();
  if (pid == 0) {
    int c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, port) < 0)
      exit(2);
    if (write(c, "ping", 4) != 4)
      exit(3);
    n = read(c, b, sizeof(b));
    if (n != 4)
      exit(4);
    n = read(c, b, sizeof(b));
    if (n != 0)
      exit(5); // 必须是干净的 EOF 0；不能是 -4(EINTR)
    close(c);
    exit(0);
  }

  fd = accept(ls);
  if (fd < 0) {
    printf("nettest2: tcp%d accept fail\n", round);
    close(ls);
    wait(&st);
    return -1;
  }
  n = read(fd, b, sizeof(b));
  if (n != 4) {
    printf("nettest2: tcp%d server read1=%d\n", round, n);
    close(fd);
    close(ls);
    wait(&st);
    return -1;
  }
  if (write(fd, "pong", 4) != 4) {
    printf("nettest2: tcp%d server write fail\n", round);
    close(fd);
    close(ls);
    wait(&st);
    return -1;
  }
  close(fd);
  close(ls);
  wait(&st);
  if (st != 0) {
    printf("nettest2: tcp%d child status=%d\n", round, st);
    return -1;
  }
  return 0;
}

static int
server_eof_test(int port)
{
  int ls, fd, pid, st, n;
  char b[16];

  ls = socket(2, 1, 0);
  if (ls < 0)
    return -1;
  if (bind(ls, port) < 0) {
    printf("nettest2: eof bind fail\n");
    close(ls);
    return -1;
  }
  if (listen(ls) < 0) {
    close(ls);
    return -1;
  }
  pid = fork();
  if (pid == 0) {
    int c = socket(2, 1, 0);
    if (c < 0)
      exit(1);
    if (connect(c, LOCAL_IP, port) < 0)
      exit(2);
    if (write(c, "bye", 3) != 3)
      exit(3);
    close(c);
    exit(0);
  }
  fd = accept(ls);
  if (fd < 0) {
    printf("nettest2: eof accept fail\n");
    close(ls);
    wait(&st);
    return -1;
  }
  n = read(fd, b, sizeof(b));
  if (n != 3) {
    printf("nettest2: eof server read1=%d\n", n);
    close(fd);
    close(ls);
    wait(&st);
    return -1;
  }
  // 此时子进程可能已退出并留下 SIGCHLD pending；仍应阻塞到 FIN 并返回 0。
  n = read(fd, b, sizeof(b));
  if (n != 0) {
    printf("nettest2: eof server read2=%d (want 0)\n", n);
    close(fd);
    close(ls);
    wait(&st);
    return -1;
  }
  close(fd);
  close(ls);
  wait(&st);
  return st == 0 ? 0 : -1;
}

static int
udp_big_test(int port)
{
  static const int sizes[] = { 1472, 4000, 4068 };
  int fd, n, i, j, ip = 0, p = 0, sz;

  fd = socket(2, 2, 0);
  if (fd < 0)
    return -1;
  if (bind(fd, port) < 0) {
    printf("nettest2: udp bind fail\n");
    close(fd);
    return -1;
  }
  for (j = 0; j < (int)(sizeof(sizes) / sizeof(sizes[0])); j++) {
    sz = sizes[j];
    for (i = 0; i < sz; i++)
      utx[i] = (char)((i * 7 + 3) & 0xff);
    if (sendto(fd, LOCAL_IP, port, utx, sz) != sz) {
      printf("nettest2: udp sendto(%d) fail\n", sz);
      close(fd);
      return -1;
    }
    n = recvfrom(fd, ubuf, sizeof(ubuf), &ip, &p);
    if (n != sz) {
      printf("nettest2: udp recv n=%d (want %d)\n", n, sz);
      close(fd);
      return -1;
    }
    for (i = 0; i < sz; i++)
      if (ubuf[i] != utx[i]) {
        printf("nettest2: udp data mismatch size=%d at %d\n", sz, i);
        close(fd);
        return -1;
      }
  }
  close(fd);
  return 0;
}

static int
cold_arp_test(void)
{
  int c, r, dt;
  uint t0;

  c = socket(2, 1, 0);
  if (c < 0)
    return -1;
  t0 = uptime();
  r = connect(c, COLD_IP, 80);
  dt = (int)(uptime() - t0);
  close(c);
  printf("nettest2: cold-arp connect r=%d elapsed=%d ticks\n", r, dt);
  // 修复前：ARP 表无条目时 ip_send 直接 -1，connect 在 0 tick 内返回。
  // 修复后：SYN 先排队，ARP 解析后补发，connect 阻塞到重传超时。
  return (r < 0 && dt >= 5) ? 0 : -1;
}

static int
udpecho_mode(void)
{
  int fd, i, n, ip = 0, port = 0, r;

  fd = socket(2, 2, 0);
  if (fd < 0) {
    printf("udpecho: socket fail\n");
    return 1;
  }
  if (bind(fd, 7777) < 0) {
    printf("udpecho: bind fail\n");
    close(fd);
    return 1;
  }
  printf("udpecho: ready on 7777\n");
  for (i = 0; i < 5; i++) {
    n = recvfrom(fd, ubuf, sizeof(ubuf), &ip, &port);
    if (n <= 0) {
      printf("udpecho: recv %d\n", n);
      break;
    }
    printf("udpecho: got %d bytes\n", n);
    r = sendto(fd, ip, port, ubuf, n);
    printf("udpecho: echo %d -> %d\n", n, r);
  }
  printf("udpecho: done %d packets\n", i);
  close(fd);
  return i == 5 ? 0 : 1;
}

int
main(int argc, char **argv)
{
  int pass = 0, total = 0;

  if (argc > 1 && strcmp(argv[1], "udpecho") == 0)
    exit(udpecho_mode());

  total++;
  if (tcp_round(8666, 1) == 0 && tcp_round(8666, 2) == 0) {
    printf("nettest2: [1] TCP echo + immediate rebind x2 OK\n");
    pass++;
  } else {
    printf("nettest2: [1] FAIL tcp round\n");
  }

  total++;
  if (server_eof_test(8667) == 0) {
    printf("nettest2: [2] server data then EOF(0) OK\n");
    pass++;
  } else {
    printf("nettest2: [2] FAIL server EOF\n");
  }

  total++;
  if (udp_big_test(8668) == 0) {
    printf("nettest2: [3] UDP loopback 1472/4000/4068 bytes OK\n");
    pass++;
  } else {
    printf("nettest2: [3] FAIL UDP 1472\n");
  }

  total++;
  if (cold_arp_test() == 0) {
    printf("nettest2: [4] cold ARP connect waits (not instant -1) OK\n");
    pass++;
  } else {
    printf("nettest2: [4] FAIL cold ARP\n");
  }

  printf("nettest2: %d/%d PASS\n", pass, total);
  exit(pass == total ? 0 : 1);
}
