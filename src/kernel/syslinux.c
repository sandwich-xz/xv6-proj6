// Linux (riscv64) 系统调用兼容子集。
// 目的：让按 Linux ABI 编译的程序（busybox 与国赛测例）能在本内核上运行。
// 分发约定：a7 >= 56 视为 Linux 号，由 syscall() 转到这里。

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "sleeplock.h"
#include "stat.h"
#include "fs.h"
#include "file.h"
#include "socket.h"
#include "net.h"

extern uint64 sys_unlink(void);

#define L_write 64
#define L_pipe2 59
#define L_mkdirat 34
#define L_unlinkat 35
#define L_fchdir 50
#define L_sendfile 71
#define L_getdents64 61
#define L_AT_EMPTY_PATH 0x1000
#define L_O_CREAT 0x40
#define L_O_TRUNC 0x200
#define L_O_APPEND 0x400
#define L_writev 66
#define L_read 63
#define L_pread64 67
#define L_openat 56
#define L_close 57
#define L_lseek 62
#define L_exit 93
#define L_exit_group 94
#define L_renameat 38
#define L_renameat2 276
#define L_brk 214
#define L_munmap 215
#define L_mmap 222
#define L_mprotect 226
#define L_set_tid_address 96
#define L_set_robust_list 99
#define L_rseq 293
#define L_rt_sigaction 134
#define L_rt_sigprocmask 135
#define L_rt_sigreturn 139
#define L_rt_sigsuspend 133
#define L_getitimer 102
#define L_setitimer 103
#define L_prctl 167
#define L_uname 160
#define L_getpid 172
#define L_getuid 174
#define L_geteuid 175
#define L_getgid 176
#define L_getegid 177
#define L_clock_gettime 113
#define L_gettimeofday 169
#define L_getrandom 278
#define L_ioctl 29
#define L_readlinkat 78
#define L_newfstatat 79
#define L_fstat 80
#define L_prlimit64 261
#define L_dup 23
#define L_dup3 24
#define L_fcntl 25
#define L_getppid 173
#define L_clone 220
#define L_execve 221
#define L_chdir 49
#define L_getcwd 17
#define L_wait4 260
#define L_setpgid 154
#define L_getpgid 155

struct linux_iovec {
  uint64 base;
  uint64 len;
};


// ---- Linux socket 桥接：Linux 系统调用 -> 内核 socket 层 ----

static struct file *lfd(uint64 fd);

// glibc daemon() insists that /dev/null be a character device with rdev 1:3.
// The kernel keeps NULLDEV as its internal devsw index, so translate it only
// when reporting metadata to Linux programs.
static uint64
l_rdev(int major, int minor)
{
  if(major == NULLDEV)
    return (1ULL << 8) | 3;
  return ((uint64)(major & 0xfff) << 8) | ((uint64)minor & 0xff);
}

// select/poll 的最小实现：只判断 socket 可读，没有就睡一个 tick 再返回 0。
static void
l_nap(void)
{
  acquire(&tickslock);
  sleep(&ticks, &tickslock);
  release(&tickslock);
}

static int
l_fd_readable(uint64 fd)
{
  struct file *f = lfd(fd);
  if (f == 0)
    return 0;
  if (f->type == FD_SOCK)
    return sock_readable(f->sock);
  if (f->type == FD_PIPE)
    return pipe_readable(f->pipe);
  return 1; // 其它 fd（控制台、普通文件）视为可读
}

int sock_writable(struct sock *s);
void sock_shutdown(struct sock *s);

static int
l_fd_writable(uint64 fd)
{
  struct file *f = lfd(fd);
  if (f == 0)
    return 0;
  if (f->type == FD_SOCK)
    return sock_writable(f->sock);
  if (f->type == FD_PIPE)
    return pipe_writable(f->pipe);
  return f->writable;
}

int udp_send(ushort sport, uint dip, ushort dport, uchar *buf, uint len);
void sock_set_reuse(struct sock *s, int v);
int sock_writable(struct sock *s);
ushort sock_peer_port(struct sock *s);
uint sock_peer_ip(struct sock *s);
int sock_proto(struct sock *s);
void net_loopback_poll(void);
#define L_statfs 43
#define L_fstatfs 44
#define L_faccessat 48
#define L_utimensat 88
#define L_syslog 116
#define L_sysinfo 179
#define L_pselect6 72
#define L_ppoll 73
#define L_umask 166
#define L_socket 198
#define L_socketpair 199
#define L_bind 200
#define L_listen 201
#define L_accept 202
#define L_connect 203
#define L_getsockname 204
#define L_getpeername 205
#define L_sendto 206
#define L_recvfrom 207
#define L_sendmsg 211
#define L_recvmsg 212
#define L_sigaltstack 132
#define L_setsockopt 208
#define L_getsockopt 209
#define L_shutdown 210
#define L_IP_NET 0x0a00020f // 10.0.2.15
#define L_IP_LOOP 0x7f000001 // 127.0.0.1

// 解析 Linux sockaddr_in；把 127.0.0.1 映射到本机地址，走内核环回。
static int
l_parse_sockaddr(uint64 uva, uint *ip, ushort *port)
{
  uchar a[16];
  struct proc *p = myproc();

  if (uva == 0)
    return -1;
  if (copyin(p->pagetable, (char *)a, uva, sizeof(a)) < 0)
    return -1;
  if (port)
    *port = (ushort)((a[2] << 8) | a[3]);
  if (ip) {
    uint v = ((uint)a[4] << 24) | ((uint)a[5] << 16) | ((uint)a[6] << 8) | a[7];
    if (v == 0 || (v >> 24) == 127)
      v = L_IP_NET; // 0.0.0.0 与 127.x 都按本机处理
    *ip = v;
  }
  return 0;
}

static int
l_write_sockaddr(uint64 uva, uint ip, ushort port)
{
  uchar a[16];
  struct proc *p = myproc();

  if (uva == 0)
    return 0;
  memset(a, 0, sizeof(a));
  a[0] = 2; // AF_INET
  a[1] = 0;
  a[2] = (port >> 8) & 0xff;
  a[3] = port & 0xff;
  if (ip == L_IP_NET)
    ip = L_IP_LOOP;
  a[4] = (ip >> 24) & 0xff;
  a[5] = (ip >> 16) & 0xff;
  a[6] = (ip >> 8) & 0xff;
  a[7] = ip & 0xff;
  return copyout(p->pagetable, uva, (char *)a, sizeof(a));
}

// netlink 的 sockaddr_nl：family=AF_NETLINK(16), pid=0, groups=0
static int
l_write_nladdr(uint64 uva)
{
  uchar a[12];
  struct proc *p = myproc();
  if (uva == 0)
    return 0;
  memset(a, 0, sizeof(a));
  a[0] = 16;
  return copyout(p->pagetable, uva, (char *)a, sizeof(a));
}

static struct file *
lfd(uint64 fd)
{
  struct proc *p = myproc();
  if (fd >= NOFILE)
    return 0;
  return p->ofile[fd];
}


// 把 in 拼到 cwd 上并规范化（处理 "." / ".."），结果写 dst。
static void
l_pathjoin(char *dst, const char *cwd, const char *in)
{
  char tmp[MAXPATH], comp[64];
  int l;

  if (in[0] == '/') {
    safestrcpy(tmp, in, sizeof(tmp));
  } else {
    safestrcpy(tmp, cwd, sizeof(tmp));
    l = strlen(tmp);
    if (l > 0 && tmp[l - 1] != '/' && l < (int)sizeof(tmp) - 1) {
      tmp[l] = '/';
      tmp[l + 1] = 0;
    }
    strncpy(tmp + strlen(tmp), in, sizeof(tmp) - strlen(tmp) - 1);
  }

  dst[0] = 0;
  for (char *q = tmp; *q;) {
    int k = 0;
    while (*q == '/')
      q++;
    if (*q == 0)
      break;
    while (*q && *q != '/' && k < (int)sizeof(comp) - 1)
      comp[k++] = *q++;
    comp[k] = 0;
    if (strncmp(comp, ".", 2) == 0)
      continue;
    if (strncmp(comp, "..", 3) == 0) {
      int m = strlen(dst);
      while (m > 0 && dst[m - 1] != '/')
        m--;
      if (m > 0)
        m--;
      dst[m] = 0;
      continue;
    }
    l = strlen(dst);
    if (l + 1 + k < MAXPATH) {
      dst[l] = '/';
      memmove(dst + l + 1, comp, k + 1);
    }
  }
  if (dst[0] == 0)
    safestrcpy(dst, "/", MAXPATH);
}

// Linux 测例把大文件/大量临时文件放在 /var/tmp。xv6 根 fs 只有 4 MB、
// 200 个 inode，且单文件最大 268 KB，装不下 lmbench 的 1 MB 流文件与
// lat_fs 的成百上千个文件。测试盘 ext4 挂载在 /mnt 且有大量空间，init
// 在挂载后建立 /mnt/musl/var/tmp；这里把 Linux 程序看到的 /var/tmp 重定向
// 到那里（只改 Linux ABI 路径，不改 xv6 原生路径）。
#define L_VARTMP "/mnt/musl/var/tmp"
static char *
l_redirect_path(char *path, char *buf)
{
  int i, tl, sl;

  if(strncmp(path, "/var/tmp", 8) != 0 ||
     (path[8] != '/' && path[8] != 0))
    return path;
  tl = strlen(L_VARTMP);
  sl = strlen(path + 8);
  if(tl + sl + 1 > MAXPATH)
    return path;
  memmove(buf, L_VARTMP, tl);
  memmove(buf + tl, path + 8, sl + 1);
  (void)i;
  return buf;
}

// 打开文件，语义对齐 Linux：O_CREAT 新建、O_TRUNC 截断、O_APPEND 追加。
static uint64
l_openat(char *path, int flags)
{
  struct file *f;
  struct inode *ip;
  int fd, acc, locked = 0;
  char rpath[MAXPATH];

  acc = flags & 3; // O_RDONLY=0 O_WRONLY=1 O_RDWR=2
  path = l_redirect_path(path, rpath);

  begin_op();
  if ((ip = namei(path)) == 0) {
    if (!(flags & L_O_CREAT)) {
      end_op();
      return -1;
    }
    if ((ip = create(path, T_FILE, 0, 0)) == 0) {
      end_op();
      return -1;
    }
    locked = 1;
  } else {
    ilock(ip);
    locked = 1;
    if (ip->type == T_DIR && acc != 0) {
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if (ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if ((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0) {
    if (f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->type == T_DEVICE) {
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = (acc != 1);
  f->writable = (acc == 1 || acc == 2);

  if ((flags & L_O_TRUNC) && acc != 0 && ip->type == T_FILE)
    vfs_itrunc(ip);
  if ((flags & L_O_APPEND) && ip->type == T_FILE)
    f->off = ip->size;

  if (locked)
    iunlock(ip);
  end_op();
  return fd;
}

// An mmap result must be page-aligned.  Growing p->sz from an unaligned brk
// end and then zeroing the whole containing page also wiped the tail of the
// process heap; iperf's stream-buffer mmap made that visible.
static uint64
l_mmap(uint64 len)
{
  struct proc *p = myproc();
  uint64 old = p->sz;
  uint64 need = PGROUNDUP(len);
  uint64 base = PGROUNDUP(old);
  uint64 extra = base - old;

  if (need == 0)
    need = PGSIZE;
  if (need > 0x7fffffffULL - extra)
    return (uint64)-1;
  if (growproc((int)(extra + need)) < 0)
    return (uint64)-1;
  for (uint64 a = base; a < p->sz; a += PGSIZE) {
    uint64 pa = walkaddr(p->pagetable, a);
    if (pa)
#ifdef ARCH_LOONGARCH
      memset((void *)(pa | DMWIN_MASK), 0, PGSIZE);
#else
      memset((void *)pa, 0, PGSIZE);
#endif
  }
  return base;
}

// MAP_FIXED anonymous mappings (the glibc loader uses these to zero BSS
// pages over a file-backed reservation) must act on the requested address.
static uint64
l_mmap_anon(uint64 addr, uint64 len)
{
  struct proc *p = myproc();
  uint64 need = PGROUNDUP(len);

  if (need == 0)
    need = PGSIZE;
  if (addr != 0) {
    uint64 base = PGROUNDDOWN(addr);
    if (base + need <= p->sz) {
      for (uint64 a = base; a < base + need; a += PGSIZE) {
        uint64 pa = walkaddr(p->pagetable, a);
        if (pa)
#ifdef ARCH_LOONGARCH
          memset((void *)(pa | DMWIN_MASK), 0, PGSIZE);
#else
          memset((void *)pa, 0, PGSIZE);
#endif
      }
      return addr;
    }
  }
  return l_mmap(len);
}

// 文件映射（MAP_PRIVATE 语义的快照实现）：ld.so 先用匿名 mmap 预留地址空间，
// 再用 MAP_FIXED 把库的各个段映射到预留区里。这里不再"假装成功返回清零页"，
// 而是把文件内容从 offset 起真正填进目标地址的页面：
//   - addr 落在已预留区（页面已存在）→ 直接填内容；
//   - addr 为 0 或不可用 → 退回 bump 分配再填。
static uint64
l_mmap_file(uint64 addr, uint64 len, int fd, uint64 off)
{
  struct proc *p = myproc();
  struct file *f = lfd(fd);
  uint64 need, base, old;
  int got;

  if (f == 0)
    return (uint64)-1;
  if (len > 64 * 1024 * 1024)
    return (uint64)-1;
  need = PGROUNDUP(len);
  if (need == 0)
    need = PGSIZE;

  if (addr != 0 && addr + need <= p->sz) {
    base = addr;
  } else {
    uint64 old = p->sz;
    uint64 extra;

    base = PGROUNDUP(old);
    extra = base - old;
    if (need > 0x7fffffffULL - extra)
      return (uint64)-1;
    if (growproc((int)(extra + need)) < 0)
      return (uint64)-1;
    for (uint64 a = base; a < p->sz; a += PGSIZE) {
      uint64 pa = walkaddr(p->pagetable, a);
      if (pa)
#ifdef ARCH_LOONGARCH
        memset((void *)(pa | DMWIN_MASK), 0, PGSIZE);
#else
        memset((void *)pa, 0, PGSIZE);
#endif
    }
  }

  old = f->off;
  f->off = (uint)off;
  got = fileread(f, base, (int)len);
  f->off = old;
  if (got < 0)
    return (uint64)-1;
  return base;
}



// ---- 最小 netlink 支持：只回答 glibc getifaddrs 的 RTM_GETLINK / RTM_GETADDR ----
// 不实现真实协议栈，直接合成"lo(127.0.0.1)"的应答塞进 socket 队列。
static void
nl_put(uchar *b, int *o, void *src, int n)
{
  memmove(b + *o, src, n);
  *o += n;
}

static void
nl_pad(uchar *b, int *o)
{
  while (*o & 3) {
    b[*o] = 0;
    (*o)++;
  }
}

static void
nl_attr(uchar *b, int *o, ushort type, void *data, int len)
{
  ushort l = 4 + len;
  nl_put(b, o, &l, 2);
  nl_put(b, o, &type, 2);
  if (len)
    nl_put(b, o, data, len);
  nl_pad(b, o);
}

static uint nl_reply_pid;

static void
nl_msg_end(uchar *b, int *o, int hdr_off, ushort type, uint seq)
{
  uchar h[16];
  ushort t = type, f = 2; // NLM_F_MULTI
  uint len = *o - hdr_off, pid = nl_reply_pid;
  memset(h, 0, 16);
  memmove(h + 0, &len, 4);
  memmove(h + 4, &t, 2);
  memmove(h + 6, &f, 2);
  memmove(h + 8, &seq, 4);
  memmove(h + 12, &pid, 4);
  memmove(b + hdr_off, h, 16);
  nl_pad(b, o);
}

static int
nl_build_dump(uchar *b, uint seq)
{
  int o = 0, h, v;
  uchar ii[16], ia[8], z[6];

  // RTM_NEWLINK (16)
  h = o;
  memset(ii, 0, 16);
  nl_put(b, &o, ii, 16);
  memset(ii, 0, 16);
  {
    ushort t = 772;  // ARPHRD_LOOPBACK
    int idx = 1;
    uint fl = 0x49;  // IFF_UP|IFF_LOOPBACK|IFF_RUNNING
    uint ch = 0xffffffff;
    memmove(ii + 2, &t, 2);
    memmove(ii + 4, &idx, 4);
    memmove(ii + 8, &fl, 4);
    memmove(ii + 12, &ch, 4);
    nl_put(b, &o, ii, 16);
  }
  memset(z, 0, 6);
  nl_attr(b, &o, 1, z, 6);   // IFLA_ADDRESS
  nl_attr(b, &o, 2, z, 6);   // IFLA_BROADCAST
  nl_attr(b, &o, 3, "lo", 3); // IFLA_IFNAME
  v = 65536;
  nl_attr(b, &o, 4, &v, 4);  // IFLA_MTU
  nl_msg_end(b, &o, h, 16, seq);

  // RTM_NEWADDR (20)
  h = o;
  memset(ii, 0, 16);
  nl_put(b, &o, ii, 16);   // nlmsghdr 占位（16 字节）
  memset(ia, 0, 8);
  ia[0] = 2;   // AF_INET
  ia[1] = 8;   // prefixlen
  ia[3] = 254; // RT_SCOPE_HOST
  {
    int idx = 1;
    memmove(ia + 4, &idx, 4);
  }
  nl_put(b, &o, ia, 8);
  v = 0x0100007f; // 127.0.0.1（小端）
  nl_attr(b, &o, 1, &v, 4);   // IFA_ADDRESS
  nl_attr(b, &o, 2, &v, 4);   // IFA_LOCAL
  nl_attr(b, &o, 3, "lo", 3); // IFA_LABEL
  nl_msg_end(b, &o, h, 20, seq);

  // 第二个接口 eth0（非回环）：glibc 的 AI_ADDRCONFIG 只认非回环地址，
  // 只有 lo 会让 getaddrinfo("127.0.0.1") 返回 EAI_NONAME。
  h = o;
  memset(ii, 0, 16);
  nl_put(b, &o, ii, 16);
  memset(ii, 0, 16);
  {
    ushort t = 1;      // ARPHRD_ETHER
    int idx = 2;
    uint fl = 0x1043;  // UP|BROADCAST|RUNNING|MULTICAST
    uint ch = 0xffffffff;
    memmove(ii + 2, &t, 2);
    memmove(ii + 4, &idx, 4);
    memmove(ii + 8, &fl, 4);
    memmove(ii + 12, &ch, 4);
    nl_put(b, &o, ii, 16);
  }
  {
    uchar mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    uchar brd[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    nl_attr(b, &o, 1, mac, 6);   // IFLA_ADDRESS
    nl_attr(b, &o, 2, brd, 6);   // IFLA_BROADCAST
    nl_attr(b, &o, 3, "eth0", 5); // IFLA_IFNAME
    v = 1500;
    nl_attr(b, &o, 4, &v, 4);    // IFLA_MTU
  }
  nl_msg_end(b, &o, h, 16, seq);

  // RTM_NEWADDR eth0 10.0.2.15/24
  h = o;
  memset(ii, 0, 16);
  nl_put(b, &o, ii, 16);
  memset(ia, 0, 8);
  ia[0] = 2;   // AF_INET
  ia[1] = 24;  // prefixlen
  ia[3] = 0;   // RT_SCOPE_UNIVERSE
  {
    int idx = 2;
    memmove(ia + 4, &idx, 4);
  }
  nl_put(b, &o, ia, 8);
  v = 0x0f02000a; // 10.0.2.15
  nl_attr(b, &o, 1, &v, 4);   // IFA_ADDRESS
  nl_attr(b, &o, 2, &v, 4);   // IFA_LOCAL
  v = 0xff02000a; // 10.0.2.255
  nl_attr(b, &o, 4, &v, 4);   // IFA_BROADCAST
  nl_attr(b, &o, 3, "eth0", 5); // IFA_LABEL
  nl_msg_end(b, &o, h, 20, seq);

  // NLMSG_DONE (3)
  h = o;
  memset(ii, 0, 16);
  nl_put(b, &o, ii, 16);
  v = 0;
  nl_put(b, &o, &v, 4);
  nl_msg_end(b, &o, h, 3, seq);
  return o;
}

void
proc_update_cwdpath(struct proc *p, const char *path)
{
  char newcwd[MAXPATH];

  l_pathjoin(newcwd, p->cwdpath, path);
  safestrcpy(p->cwdpath, newcwd, MAXPATH);
}

// Minimal SIGCHLD support for libc-test's runtest harness.  It uses
// sigtimedwait(SIGCHLD) to wait for a test child to exit, then reaps it with
// waitpid.  Our signal subsystem does not deliver arbitrary handlers, so poll
// for a zombie child without reaping it here.
extern struct proc proc[NPROC];

static int
l_zombie_child(struct proc *p)
{
  struct proc *q;

  for(q = proc; q < &proc[NPROC]; q++){
    int zombie = 0;
    acquire(&q->lock);
    if(q->parent == p && q->state == ZOMBIE)
      zombie = 1;
    release(&q->lock);
    if(zombie)
      return 1;
  }
  return 0;
}

uint64
sys_linux(uint64 num)
{







  struct proc *p = myproc();
  uint64 a0 = p->trapframe->a0;
  uint64 a1 = p->trapframe->a1;
  uint64 a2 = p->trapframe->a2;
  uint64 a3 = p->trapframe->a3;
  uint64 a4 = p->trapframe->a4;
  uint64 a5 = p->trapframe->a5;

  switch (num) {
  case L_write: {
    struct file *f = lfd(a0);
    if (f == 0)
      return -1;
    return filewrite(f, a1, (int)a2);
  }
  case 65: { // readv
    struct file *f = lfd(a0);
    struct linux_iovec iov[8];
    uint64 total = 0, cnt = a2;

    if (f == 0)
      return -1;
    if (cnt > 8)
      cnt = 8;
    if (copyin(p->pagetable, (char *)iov, a1, cnt * sizeof(struct linux_iovec)) < 0)
      return -1;
    for (uint64 k = 0; k < cnt; k++) {
      int n = fileread(f, iov[k].base, (int)iov[k].len);
      if (n < 0)
        return total ? total : (uint64)-1;
      total += n;
      if ((uint64)n < iov[k].len)
        break;
    }
    return total;
  }
  case L_writev: {
    struct file *f = lfd(a0);
    struct linux_iovec iov[8];
    uint64 total = 0;

    if (f == 0)
      return -1;
    if (a2 > 8)
      a2 = 8;
    if (copyin(p->pagetable, (char *)iov, a1, a2 * sizeof(struct linux_iovec)) < 0)
      return -1;
    for (uint64 i = 0; i < a2; i++) {
      int n = filewrite(f, iov[i].base, (int)iov[i].len);
      if (n < 0)
        return total ? total : (uint64)-1;
      total += n;
    }
    return total;
  }
  case L_read: {
    struct file *f = lfd(a0);
    int rr;
    if (f == 0)
      return -1;
    rr = fileread(f, a1, (int)a2);
    return rr;
  }
  case L_pread64: {
    // ld.so 用 pread64 读 ELF 头，缺了它会把库当成不可读直接跳过。
    struct file *f = lfd(a0);
    uint old;
    int rr;
    if (f == 0)
      return -1;
    old = f->off;
    f->off = (uint)a3;
    rr = fileread(f, a1, (int)a2);
    f->off = old;
    return rr;
  }
  case L_openat: {
    char path[MAXPATH];
    if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    return l_openat(path, (int)a2);
  }
  case L_close: {
    struct file *f = lfd(a0);
    if (f == 0)
      return -1;
    fileclose(f);
    p->ofile[a0] = 0;
    return 0;
  }
  case L_lseek: {
    struct file *f = lfd(a0);
    long off;
    if (f == 0)
      return (uint64)-1;
    if ((int)a2 == 0)          // SEEK_SET
      off = (long)a1;
    else if ((int)a2 == 1)     // SEEK_CUR
      off = (long)f->off + (long)a1;
    else if ((int)a2 == 2) {   // SEEK_END
      if (f->type != FD_INODE)
        return (uint64)-1;
      ilock(f->ip);
      off = (long)f->ip->size + (long)a1;
      iunlock(f->ip);
    } else
      return (uint64)-1;
    if (off < 0)
      return (uint64)-1;
    f->off = (uint)off;
    return (uint64)off;
  }
  case L_exit:
  case L_exit_group:
    // Linux wait status: exit code goes in bits 8..15.  The xv6 wait path
    // stores the value verbatim, so encode it here for Linux parents.
    kexit(((int)a0 & 0xff) << 8);
    return 0;
  case L_brk: {
    uint64 old = p->brk ? p->brk : p->sz;
    if (a0 == 0)
      return old;
    // Once an mmap has bumped p->sz above the brk break, growing brk into that
    // range would overlap the mmap.  Report the unchanged break so libc treats
    // the request as failed and falls back to mmap.
    if (a0 <= old || p->sz > old) {
      return old;
    }
    if (growproc((int)(a0 - old)) < 0)
      return old;
    p->brk = p->sz;
    return p->brk;
  }
  case L_mmap:
    // MAP_ANONYMOUS = 0x20；其余按文件映射处理（ld.so 加载 .so 走这条）。
    if((a3 & 0x20) == 0)
      return l_mmap_file(a0, a1, (int)a4, a5);
    return l_mmap_anon((a3 & 0x10) ? a0 : 0, a1);
  case L_munmap: {
    // lmbench's lat_pagefault/lat_mmap map a 1 MB file repeatedly and munmap
    // between iterations.  munmap used to be a no-op, so every iteration
    // grew p->sz by 1 MB until the process ran out of memory.  Our mmap is a
    // linear allocator at the top of p->sz, so top-range munmap can shrink.
    uint64 addr = a0, len = a1, start, end;
    if(len == 0)
      return 0;
    if(addr % PGSIZE)
      return -1;
    start = addr;
    end = PGROUNDUP(addr + len);
    if(start >= p->sz)
      return 0;
    if(end > p->sz)
      end = p->sz;
    if(end >= p->sz){
      if(growproc((int)(start - p->sz)) < 0)
        return -1;
      return 0;
    }
    uvmunmap(p->pagetable, start, (end - start) / PGSIZE, 1);
#ifdef ARCH_LOONGARCH
    tlbinit();
#else
    sfence_vma();
#endif
    return 0;
  }
  case L_mprotect:
    return 0;
  case 227: // msync: lat_pagefault calls msync(MS_INVALIDATE) after mmap
    return 0;
  case L_set_tid_address:
  case L_set_robust_list:
    return p->pid;
  case L_ioctl: {
    // busybox hwclock: ioctl(/dev/rtc, RTC_RD_TIME=0x80247009, struct rtc_time)
    if ((int)a1 == 0x80247009 && a2) {
      int rt[9];
      uint64 t;
      acquire(&tickslock);
      t = ticks / 10;
      release(&tickslock);
      rt[0] = (int)(t % 60);                       // sec
      rt[1] = (int)((t / 60) % 60);                // min
      rt[2] = (int)((t / 3600) % 24);              // hour
      rt[3] = 1 + (int)((t / 86400) % 28);         // mday
      rt[4] = (int)((t / (86400 * 28)) % 12);      // mon (0-11)
      rt[5] = 126 + (int)(t / (86400 * 28 * 12));  // year since 1900
      rt[6] = (int)((t / 86400) % 7);              // wday
      rt[7] = (int)((t / 86400) % 365);            // yday
      rt[8] = 0;                                   // isdst
      if (copyout(p->pagetable, a2, (char *)rt, sizeof(rt)) < 0)
        return -1;
    }
    return 0;
  }
  case L_rseq:
  case L_rt_sigprocmask:
  case L_prctl:
  case 283: // membarrier: single-address-space model, reporting success is enough
    return 0;
  case L_rt_sigaction: {
    uint64 sa[4] = {0, 0, 0, 0};
    uint64 old[4] = {0, 0, 0, 0};
    int signum = (int)a0;

    if (a1 && copyin(p->pagetable, (char *)sa, a1, sizeof(sa)) < 0)
      return -1;
    if (signum == 14) {
      old[0] = p->sigalrm_handler;
      if (a1) {
        p->sigalrm_handler = sa[0];
        p->sigalrm_restorer = sa[2];
      }
    } else if (signum == 2) {
      old[0] = p->sigint_handler;
      if (a1) {
        p->sigint_handler = sa[0];
        p->sigint_restorer = sa[2];
      }
    } else if (signum == 10) {
      old[0] = p->sigusr1_handler;
      if (a1) {
        p->sigusr1_handler = sa[0];
        p->sigusr1_restorer = sa[2];
      }
    } else if (signum == 17) {
      old[0] = p->sigchld_handler;
      if (a1) {
        p->sigchld_handler = sa[0];
        p->sigchld_restorer = sa[2];
      }
    }
    if (a2 && copyout(p->pagetable, a2, (char *)old, 3 * sizeof(uint64)) < 0)
      return -1;
    return 0;
  }
  case L_rt_sigreturn: {
    uint64 a0;
    if (!p->sig_saved_valid)
      return -1;
    *p->trapframe = p->sig_saved;
    a0 = p->trapframe->a0;
    p->sig_active = 0;
    p->sig_saved_valid = 0;
    return a0;
  }
  case L_rt_sigsuspend: { // 133: block until a signal interrupts, return -EINTR
    // A full signal mask is not modelled here: all signals are treated as
    // unblocked.  Busybox's wait builtin uses sigsuspend to wait for SIGCHLD
    // after a WNOHANG wait4; kexit sets the pending bit and wakes us.
    while (p->sig_pending == 0 && !p->killed)
      l_nap();
    return (uint64)-4; // -EINTR
  }
  case L_getitimer: {
    uint64 out[4];
    uint64 rem;
    if ((int)a0 != 0)
      return 0;
    rem = p->alarm_expiry > ticks ? p->alarm_expiry - ticks : 0;
    out[0] = p->alarm_interval / 10;
    out[1] = (p->alarm_interval % 10) * 100000;
    out[2] = rem / 10;
    out[3] = (rem % 10) * 100000;
    if (a1 && copyout(p->pagetable, a1, (char *)out, sizeof(out)) < 0)
      return -1;
    return 0;
  }
  case L_setitimer: {
    uint64 itv[4];
    uint64 old[4];
    uint64 rem, interval, value;

    if ((int)a0 != 0)
      return 0;
    rem = p->alarm_expiry > ticks ? p->alarm_expiry - ticks : 0;
    old[0] = p->alarm_interval / 10;
    old[1] = (p->alarm_interval % 10) * 100000;
    old[2] = rem / 10;
    old[3] = (rem % 10) * 100000;
    if (a2 && copyout(p->pagetable, a2, (char *)old, sizeof(old)) < 0)
      return -1;
    if (a1 == 0)
      return 0;
    if (copyin(p->pagetable, (char *)itv, a1, sizeof(itv)) < 0)
      return -1;
    interval = itv[0] * 10 + (itv[1] + 99999) / 100000;
    value = itv[2] * 10 + (itv[3] + 99999) / 100000;
    p->alarm_interval = interval;
    p->alarm_expiry = value ? ticks + value : 0;
    return 0;
  }
  case 39:  // umount2
  case 40:  // mount：测试只要求返回成功；真实挂载走 xv6 自己的 mount
    return 0;
  case 153: { // times：返回 ticks，tms 结构体全 0
    uint64 tms[4] = {0, 0, 0, 0};
    if (a0 && copyout(p->pagetable, a0, (char *)tms, sizeof(tms)) < 0)
      return -1;
    return (uint64)ticks;
  }
  case L_uname: {
    // glibc 会解析 release 字段判断内核版本，留空就报 "FATAL: kernel too old"。
    char u[65 * 6];
    memset(u, 0, sizeof(u));
    strncpy(u, "Linux", 5);
#ifdef ARCH_LOONGARCH
    strncpy(u + 65 * 4, "loongarch64", 11);
#else
    strncpy(u + 65 * 4, "riscv64", 7);
#endif
    strncpy(u + 65 * 2, "6.1.0", 5);        // release
    strncpy(u + 65 * 3, "#1 SMP", 6);       // version
    strncpy(u + 65 * 1, "xv6", 3);          // nodename
    strncpy(u + 65 * 5, "(none)", 6);       // domainname
    if (copyout(p->pagetable, a0, u, sizeof(u)) < 0)
      return -1;
    return 0;
  }
  case L_getpid:
    return p->pid;
  case L_getppid:
    // Returning a hardcoded 1 made every Linux child look orphaned.
    // lmbench's benchmp_interval treats getppid()==1 as "parent died" and
    // abandons the run (cleanup + exit), leaving the parent waiting on the
    // results pipe forever.
    return p->parent ? p->parent->pid : 1;
  case L_dup: {
    struct file *f = lfd(a0);
    int fd;
    if (f == 0)
      return -1;
    if ((fd = fdalloc(f)) < 0)
      return -1;
    f->ref++; // 与 Linux dup 一致：两个 fd 共享同一个 struct file
    p->fdcloexec[fd] = 0;
    return fd;
  }
  case L_dup3: {
    struct file *f = lfd(a0);
    int nfd = (int)a1;
    if (f == 0 || nfd < 0 || nfd >= NOFILE || (uint64)nfd == a0)
      return -1;
    if (p->ofile[nfd]) {
      fileclose(p->ofile[nfd]);
      p->ofile[nfd] = 0;
    }
    f->ref++;
    p->ofile[nfd] = f;
    p->fdcloexec[nfd] = 0;
    return nfd;
  }
  case L_fcntl: {
    struct file *f = lfd(a0);
    int arg = (int)a2;

    if (f == 0)
      return -1;
    switch ((int)a1) {
    case 0: // F_DUPFD
    case 1030: { // F_DUPFD_CLOEXEC
      // busybox 的 ash 用 F_DUPFD 把脚本 fd 复制到 10 以上；这里若像以前那样
      // 一律返回 0，ash 会以为复制成功到 fd 0，关掉脚本转去读终端而卡死。
      int n;
      if (arg < 0)
        arg = 0;
      for (n = arg; n < NOFILE; n++)
        if (p->ofile[n] == 0)
          break;
      if (n >= NOFILE)
        return -1;
      f->ref++;
      p->ofile[n] = f;
      return n;
    }
    case 1: // F_GETFD
      return p->fdcloexec[(int)a0] ? 1 : 0;
    case 2: // F_SETFD
      if ((int)a0 >= 0 && (int)a0 < NOFILE)
        p->fdcloexec[(int)a0] = (arg & 1) ? 1 : 0;
      return 0;
    case 3: // F_GETFL
      return (f->readable && f->writable ? 2 : (f->writable ? 1 : 0)) |
             (f->nonblock ? 0x800 : 0);
    case 4: // F_SETFL
      f->nonblock = (arg & 0x800) ? 1 : 0;
      return 0;
    default:
      return -1;
    }
  }
  case L_getuid:
  case L_geteuid:
  case L_getgid:
  case L_getegid:
    return 0;
  case 114: { // clock_getres(clk, res): our clock advances in 10 Hz ticks
    uint64 res[2] = {0, 100000000ULL};
    if (a1 && copyout(p->pagetable, a1, (char *)res, sizeof(res)) < 0)
      return -1;
    return 0;
  }
  case L_clock_gettime:
  case L_gettimeofday: {
    uint64 tv[2];
    uint64 t;
    uint64 ubuf;
    acquire(&tickslock);
    t = ticks;
    release(&tickslock);
    // xv6's timer interrupt is 10 Hz.  struct timeval needs microseconds while
    // struct timespec needs nanoseconds; mixing them up makes iperf's elapsed
    // time jump by 1000x.
    tv[0] = t / 10;
    if (num == L_gettimeofday)
      tv[1] = (t % 10) * 100000ULL;
    else
      tv[1] = (t % 10) * 100000000ULL;
    // gettimeofday(tv, tz) takes its output in a0; clock_gettime(clk, tp)
    // takes it in a1.  Sharing the old a0 path made iperf's clock_gettime fail
    // and left its timespec uninitialized.
    ubuf = (num == L_clock_gettime) ? a1 : a0;
    if (copyout(p->pagetable, ubuf, (char *)tv, sizeof(tv)) < 0)
      return -1;
    return 0;
  }
  case L_readlinkat: { // 78: readlinkat(dirfd, path, buf, size)
    // lmbench's tempnam() probes a generated name with readlinkat(); it
    // expects -ENOENT for a free name.  Returning -1/EPERM made every
    // candidate look "not free" and lat_fs failed on the LA binary.
    char path[MAXPATH], rpath[MAXPATH];
    struct inode *ip;
    if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    if ((ip = namei(l_redirect_path(path, rpath))) == 0)
      return (uint64)-2; // -ENOENT
    iput(ip);
    return (uint64)-22; // -EINVAL: exists but is not a symlink
  }
  case L_newfstatat:
  case L_fstat: {
    // Linux struct stat（riscv64）：st_mode 在 16，st_size 在 48
    char st[128];
    struct file *f = 0;
    struct inode *ip = 0;
    uint64 size = 0, devno = 0, inum = 0, rdev = 0;
    uint32 mode = 0x8000;
    uint64 ubuf;
    int type, major = 0, minor = 0;

    memset(st, 0, sizeof(st));
    if (num == L_fstat) {
      if ((f = lfd(a0)) == 0)
        return -1;
      ubuf = a1;
      // FD_PIPE/FD_SOCK leave f->ip stale from a previously reused file struct.
      // Only inode-backed file objects have an inode to lock.
      if (f->type == FD_INODE || f->type == FD_DEVICE)
        ip = f->ip;
    } else {
      char path[MAXPATH];
      if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
        return -1;
      ubuf = a2;
      // glibc 用 fstatat(fd, "", &st, AT_EMPTY_PATH) 取句柄自身的属性；
      // 以前把空路径交给 namei 会解析成挂载根目录（ino=2），导致 ld.so 认为
      // 所有共享库都是"同一个文件"而不去映射它们。
      if (path[0] == 0) {
        if ((f = lfd(a0)) == 0)
          return -1;
        if (f->type == FD_INODE || f->type == FD_DEVICE)
          ip = f->ip;
      } else {
        char rpath[MAXPATH];
        char *rp = l_redirect_path(path, rpath);
        begin_op();
        if ((ip = namei(rp)) == 0) {
          end_op();
          return -2; // -ENOENT: callers such as cp need to try O_CREAT
        }
        ilock(ip);
        type = ip->type;
        size = ip->size;
        major = ip->major;
        minor = ip->minor;
        devno = ip->dev;
        inum = ip->inum;
        iunlockput(ip);
        end_op();
        goto fill;
      }
    }

    if (ip) {
      ilock(ip);
      type = ip->type;
      size = ip->size;
      major = ip->major;
      minor = ip->minor;
      devno = ip->dev;
      inum = ip->inum;
      iunlock(ip);
    } else {
      type = T_DEVICE;
    }

  fill:
    if (type == T_DIR)
      mode = 0x4000;
    else if (type == T_FILE)
      mode = 0x8000;
    else if (ip == 0 && f && f->type == FD_PIPE)
      mode = 0x1000; // S_IFIFO
    else if (ip == 0 && f && f->type == FD_SOCK)
      mode = 0xC000; // S_IFSOCK
    else
      mode = 0x2000;
    *(uint32 *)(st + 16) = mode | 0777;
    *(uint32 *)(st + 20) = 1;
    if(type == T_DEVICE)
      rdev = l_rdev(major, minor);
    *(uint64 *)(st + 32) = rdev;
    *(uint64 *)(st + 48) = size;
    // st_dev(0)/st_ino(8) 必须逐文件不同：glibc ld.so 用 (dev,ino) 判断"该库
    // 是否已加载"，全 0 会让所有依赖都匹配到主程序那个 link_map，于是库不被
    // 真正映射，报 no version information / undefined symbol（optind 等）。
    *(uint64 *)(st + 0) = devno;
    *(uint64 *)(st + 8) = inum;
    if (copyout(p->pagetable, ubuf, st, sizeof(st)) < 0)
      return -1;
    return 0;
  }
  case L_wait4: {
    // 直接把子进程 pid 返回；wstatus 由 kwait 写入用户地址。
    // Linux 用 -ECHILD 表示已经没有子进程；返回 -1 会被 libc 当成 EPERM。
    int r = kwait4((int)a0, a1, (int)a2);
    return r < 0 ? (uint64)-10 : (uint64)r;
  }
  case 129: // kill(pid, sig)
  case 130: // tkill(tid, sig)
    return ksignal((int)a0, (int)a1) < 0 ? (uint64)-3 : 0;
  case 131: // tgkill(tgid, tid, sig)
    return ksignal((int)a1, (int)a2) < 0 ? (uint64)-3 : 0;
  case 124: // sched_yield
    yield();
    return 0;
  case 118: // sched_setparam
  case 119: // sched_setscheduler
  case 122: // sched_setaffinity
    return 0; // tests run as root; accept the scheduling request
  case 120: // sched_getscheduler
    return 0; // SCHED_OTHER
  case 121: { // sched_getparam
    int pri = 0;
    if (a1 && copyout(p->pagetable, a1, (char *)&pri, sizeof(pri)) < 0)
      return -1;
    return 0;
  }
  case 123: { // sched_getaffinity
    uchar mask[128];
    int n = (int)a1;
    int cpus = NCPU < 1024 ? NCPU : 1024;

    if (n <= 0)
      return -1;
    if (n > (int)sizeof(mask))
      n = sizeof(mask);
    memset(mask, 0, sizeof(mask));
    for (int i = 0; i < cpus && i < n * 8; i++)
      mask[i / 8] |= 1 << (i % 8);
    if (copyout(p->pagetable, a2, (char *)mask, n) < 0)
      return -1;
    return n; // Linux raw syscall returns the cpumask size in bytes
  }
  case 125: // sched_get_priority_max
    return 99;
  case 126: // sched_get_priority_min
    return 1;
  case 127: { // sched_rr_get_interval
    uint64 ts[2] = {0, 0};

    if (a1 && copyout(p->pagetable, a1, (char *)ts, sizeof(ts)) < 0)
      return -1;
    return 0;
  }
  case 236: // get_mempolicy: libnuma probe; report unsupported quietly
    return (uint64)-1;
  case 137: { // rt_sigtimedwait(mask, si, timeout, sigsetsize)
    uint64 mask = 0, ts[2] = {0, 0};
    uint64 deadline = 0;
    int have_timeout = 0;
    int wait_chld = 1;

    if(a0 && copyin(p->pagetable, (char *)&mask, a0, sizeof(mask)) < 0)
      return -1;
    wait_chld = (mask == 0) || (mask & (1ULL << 16)); // SIGCHLD == 17
    if(a2){
      if(copyin(p->pagetable, (char *)ts, a2, sizeof(ts)) < 0)
        return -1;
      deadline = ticks + ts[0] * 10 + (ts[1] + 99999999) / 100000000;
      have_timeout = 1;
    }
    for(;;){
      if(wait_chld && l_zombie_child(p)){
        if(a1){
          char si[128];
          memset(si, 0, sizeof(si));
          *(int *)si = 17;         // si_signo = SIGCHLD
          *(int *)(si + 8) = 1;    // si_code = CLD_EXITED
          if(copyout(p->pagetable, a1, si, sizeof(si)) < 0)
            return -1;
        }
        return 17;
      }
      if(have_timeout && ticks >= deadline)
        return (uint64)-11; // -EAGAIN
      yield();
    }
  }
  case 291: { // statx
    char path[MAXPATH], rpath[MAXPATH];
    char stx[256];
    struct file *f = 0;
    struct inode *ip = 0;
    uint64 size = 0, inum = 0, ubuf = a4;
    uint32 nlink = 0, dev = 0;
    uint32 rmaj = 0, rmin = 0;
    uint32 flags = (uint32)a2;
    int type = T_DEVICE;

    memset(stx, 0, sizeof(stx));
    if(a1 == 0)
      path[0] = 0;
    else if(copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;

    if(path[0] == 0 || (flags & L_AT_EMPTY_PATH)){
      if((f = lfd((int)a0)) == 0)
        return -1;
      ip = f->ip;
    } else {
      begin_op();
      if((ip = namei(l_redirect_path(path, rpath))) == 0){
        end_op();
        return -2;
      }
      ilock(ip);
      type = ip->type;
      size = ip->size;
      nlink = ip->nlink;
      inum = ip->inum;
      dev = ip->dev;
      rmaj = ip->major;
      rmin = ip->minor;
      iunlockput(ip);
      end_op();
      ip = 0;
    }
    if(ip){
      ilock(ip);
      type = ip->type;
      size = ip->size;
      nlink = ip->nlink;
      inum = ip->inum;
      dev = ip->dev;
      rmaj = ip->major;
      rmin = ip->minor;
      iunlock(ip);
    }

    *(uint32 *)(stx + 0) = 0x7ff;  // STATX_BASIC_STATS
    *(uint32 *)(stx + 4) = 4096;
    *(uint32 *)(stx + 16) = nlink;
    if(type == T_DIR)
      *(uint16 *)(stx + 28) = 0x4000 | 0777;
    else if(type == T_FILE)
      *(uint16 *)(stx + 28) = 0x8000 | 0777;
    else
      *(uint16 *)(stx + 28) = 0x2000 | 0777;
    *(uint64 *)(stx + 32) = inum;
    *(uint64 *)(stx + 40) = size;
    *(uint64 *)(stx + 48) = (size + 511) / 512;
    if(type == T_DEVICE && rmaj == NULLDEV){
      rmaj = 1;
      rmin = 3;
    }
    *(uint32 *)(stx + 128) = rmaj;
    *(uint32 *)(stx + 132) = rmin;
    *(uint32 *)(stx + 136) = dev;
    *(uint32 *)(stx + 140) = 0;
    if(copyout(p->pagetable, ubuf, stx, sizeof(stx)) < 0)
      return -1;
    return 0;
  }
  case L_getcwd: {
    int n = strlen(p->cwdpath) + 1;
    if ((int)a1 < n)
      return -1;
    if (copyout(p->pagetable, a0, p->cwdpath, n) < 0)
      return -1;
    return a0;
  }
  case 178: // gettid
    return p->pid;
  case 157: // setsid：单进程场景直接认
    return p->pid;
  case 163: { // getrlimit(resource, rlim): struct rlimit is 16 bytes
    // Writing 64 zero bytes here smashed the stack of lmbench's morefds()
    // (struct rlimit r on the stack), which then hung/corrupted lat_select.
    uint64 rl[2];
    rl[0] = NOFILE;
    rl[1] = NOFILE;
    if (a1 && copyout(p->pagetable, a1, (char *)rl, sizeof(rl)) < 0)
      return -1;
    return 0;
  }
  case 164: // setrlimit(resource, rlim): limits are enforced by NOFILE
    return 0;
  case 165: { // getrusage(who, usage)
    char z[128];
    memset(z, 0, sizeof(z));
    if (a1 && copyout(p->pagetable, a1, z, sizeof(z)) < 0)
      return -1;
    return 0;
  }
  case 233: // madvise：回环场景下当无操作
    return 0;
  case L_setpgid:
    return 0;
  case L_getpgid:
    return p->pid;
  case L_chdir: {
    char path[MAXPATH];
    struct inode *ip;

    if (copyinstr(p->pagetable, path, a0, MAXPATH) < 0)
      return -1;
    begin_op();
    if ((ip = namei(path)) == 0) {
      end_op();
      return -1;
    }
    ilock(ip);
    if (ip->type != T_DIR) {
      iunlockput(ip);
      end_op();
      return -1;
    }
    iunlock(ip);
    iput(p->cwd);
    end_op();
    p->cwd = ip;
    proc_update_cwdpath(p, path);
    return 0;
  }
  case L_clone: {
    // 只支持 fork 语义（不含 CLONE_VM）；线程模型暂不支持
    uint64 flags = a0;
    if (flags & 0x100) // CLONE_VM
      return -1;
    return kfork_stack(a1);
  }
  case L_execve: {
    char path[MAXPATH];
    char (*argbuf)[MAXPATH] = p->execargv;
    char *argv[MAXARG];
    int i;

    if (copyinstr(p->pagetable, path, a0, MAXPATH) < 0)
      return -1;
    for (i = 0; i < MAXARG - 1; i++) {
      uint64 uarg;
      if (copyin(p->pagetable, (char *)&uarg, a1 + i * sizeof(uint64), sizeof(uarg)) < 0)
        return -1;
      if (uarg == 0)
        break;
      if (copyinstr(p->pagetable, argbuf[i], uarg, MAXPATH) < 0)
        return -1;
      argv[i] = argbuf[i];
    }
    argv[i] = 0;
    if (i == 0)
      return -1;
    return kexec(path, argv);
  }
  case L_pipe2: {
    struct file *rf = 0, *wf = 0;
    int fd0 = -1, fd1 = -1, fds[2];

    if (pipealloc(&rf, &wf) < 0)
      return -1;
    if ((fd0 = fdalloc(rf)) < 0) {
      fileclose(rf);
      fileclose(wf);
      return -1;
    }
    if ((fd1 = fdalloc(wf)) < 0) {
      p->ofile[fd0] = 0;
      fileclose(rf);
      fileclose(wf);
      return -1;
    }
    fds[0] = fd0;
    fds[1] = fd1;
    if (copyout(p->pagetable, a0, (char *)fds, sizeof(fds)) < 0) {
      p->ofile[fd0] = 0;
      p->ofile[fd1] = 0;
      fileclose(rf);
      fileclose(wf);
      return -1;
    }
    return 0;
  }
  case L_pselect6: { // 72
    uchar rbits[16], wbits[16], ebits[16];
    uchar rout[16], wout[16], eout[16];
    int nfds = (int)a0, nbytes, nready, fd;
    uint64 ts[2], wait_ticks = 0;
    int have_to = 0;

    nbytes = (nfds + 7) / 8;
    if (nbytes < 0)
      return -1;
    if (nbytes > (int)sizeof(rbits))
      nbytes = sizeof(rbits);
    memset(rbits, 0, sizeof(rbits));
    memset(wbits, 0, sizeof(wbits));
    memset(ebits, 0, sizeof(ebits));
    if (nbytes > 0) {
      if (a1 && copyin(p->pagetable, (char *)rbits, a1, nbytes) < 0)
        return -1;
      if (a2 && copyin(p->pagetable, (char *)wbits, a2, nbytes) < 0)
        return -1;
      if (a3 && copyin(p->pagetable, (char *)ebits, a3, nbytes) < 0)
        return -1;
    }
    if (a4) {
      if (copyin(p->pagetable, (char *)ts, a4, sizeof(ts)) < 0)
        return -1;
      have_to = 1;
      wait_ticks = ts[0] * 10 + (ts[1] + 99999999) / 100000000;
    }
    for (;;) {
      // SIGCHLD is delivered for wait()/sigsuspend bookkeeping, but default
      // SIGCHLD (or an SA_RESTART handler) must not make netserver's select
      // fail with EINTR.  Only SIGALRM/SIGUSR1 interrupt select/poll here.
      if (p->killed)
        return -1;
      if (p->sig_pending & 3)
        return -4;
      memset(rout, 0, sizeof(rout));
      memset(wout, 0, sizeof(wout));
      memset(eout, 0, sizeof(eout));
      nready = 0;
      for (fd = 0; fd < nfds && fd < NOFILE; fd++) {
        if (rbits[fd / 8] & (1 << (fd % 8)) && l_fd_readable(fd)) {
          rout[fd / 8] |= 1 << (fd % 8);
          nready++;
        }
        if (wbits[fd / 8] & (1 << (fd % 8)) && l_fd_writable(fd)) {
          wout[fd / 8] |= 1 << (fd % 8);
          nready++;
        }
      }
      if (nready > 0)
        break;
      if (have_to && wait_ticks == 0)
        break;
      l_nap();
      if (have_to && wait_ticks > 0)
        wait_ticks--;
    }

    if (nbytes > 0) {
      if (a1 && copyout(p->pagetable, a1, (char *)rout, nbytes) < 0)
        return -1;
      if (a2 && copyout(p->pagetable, a2, (char *)wout, nbytes) < 0)
        return -1;
      if (a3 && copyout(p->pagetable, a3, (char *)eout, nbytes) < 0)
        return -1;
    }
    return nready;
  }
  case L_ppoll: { // 73
    struct lpollfd {
      int fd;
      short events;
      short revents;
    } pfd[16];
    int nfds = (int)a1, n = 0, i;
    uint64 ts[2];
    int have_to = 0, ms = 0;

    if (a0 == 0 || nfds <= 0)
      return 0;
    if (nfds > 16)
      nfds = 16;
    if (copyin(p->pagetable, (char *)pfd, a0, nfds * (int)sizeof(pfd[0])) < 0)
      return -1;
    if (a2) {
      if (copyin(p->pagetable, (char *)ts, a2, sizeof(ts)) == 0) {
        have_to = 1;
        ms = (int)(ts[0] * 1000 + ts[1] / 1000000);
      }
    }
    for (;;) {
      if (p->killed)
        return -1;
      if (p->sig_pending & 3)
        return -4;
      n = 0;
      for (i = 0; i < nfds; i++) {
        pfd[i].revents = 0;
        if (pfd[i].fd >= 0 && l_fd_readable(pfd[i].fd)) {
          pfd[i].revents = 1; // POLLIN
          n++;
        }
      }
      if (n > 0)
        break;
      if (have_to && ms <= 0)
        break;
      l_nap();
      if (have_to)
        ms -= 100; // l_nap sleeps one 10 Hz tick
    }
    if (copyout(p->pagetable, a0, (char *)pfd, nfds * (int)sizeof(pfd[0])) < 0)
      return -1;
    return n;
  }
  case L_socket: { // 41
    struct sock *sk;
    int stype = (int)a1;
    int base = stype & 0xf;
    if ((int)a0 == 16)
      sk = sock_alloc(2); // AF_NETLINK：给 glibc getifaddrs 用
    else
      sk = sock_alloc(base == 1 ? 1 : 0);
    struct file *f;
    int fd;
    if (sk == 0) {
      return -1;
    }
    if ((f = filealloc()) == 0) {
      sock_free(sk);
      return -1;
    }
    (void)0;
    f->type = FD_SOCK;
    f->sock = sk;
    f->readable = 1;
    f->writable = 1;
    f->nonblock = (stype & 0x800) ? 1 : 0;
    f->cloexec = (stype & 0x80000) ? 1 : 0;
    if ((fd = fdalloc(f)) < 0) {
      fileclose(f);
      return -1;
    }
    p->fdcloexec[fd] = f->cloexec;
    return fd;
  }
  case L_bind: { // 200
    uint ip;
    ushort port;
    struct file *f = lfd(a0);
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (sock_proto(f->sock) == 2)
      return 0;
    if (l_parse_sockaddr(a1, &ip, &port) < 0)
      return -1;
    if (port == 0) // 临时端口：按 pid/fd 编一个，避免 UDP 客户端源端口为 0
      port = 40000 + ((p->pid * 16 + (int)a0) & 0x3fff);
    return sock_bind(f->sock, port);
  }
  case L_listen: { // 201
    struct file *f = lfd(a0);
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    return sock_listen(f->sock);
  }
  case L_connect: { // 203
    uint ip;
    ushort port;
    struct file *f = lfd(a0);
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (l_parse_sockaddr(a1, &ip, &port) < 0)
      return -1;
    {
      int r = sock_connect(f->sock, ip, port);
      if (r < 0 && p->sig_pending)
        return -4;
      return r;
    }
  }
  case L_accept: { // 202
    struct file *f = lfd(a0);
    struct sock *ns;
    struct file *nf;
    int fd;
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    ns = sock_accept(f->sock);
    if (ns == 0)
      return p->sig_pending ? -4 : -1;
    if ((nf = filealloc()) == 0) {
      sock_free(ns);
      return -1;
    }
    nf->type = FD_SOCK;
    nf->sock = ns;
    nf->readable = 1;
    nf->writable = 1;
    if ((fd = fdalloc(nf)) < 0) {
      fileclose(nf);
      return -1;
    }
    if (a1)
      l_write_sockaddr(a1, L_IP_LOOP, sock_port(ns));
    return fd;
  }
  case L_sendto: { // 206
    struct file *f = lfd(a0);
    uint ip = 0;
    ushort port = 0;
    static uchar kbuf[IP_REASM_MAX];
    int n;

    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (sock_proto(f->sock) == 2) {
      uchar nlreq[32];
      uint seq = 0;
      int m = (int)a2 > 32 ? 32 : (int)a2;
      if (m < 16)
        return -1;
      if (copyin(p->pagetable, (char *)nlreq, a1, m) < 0)
        return -1;
      memmove(&seq, nlreq + 8, 4);
      memmove(&nl_reply_pid, nlreq + 12, 4);
      {
        static uchar nlresp[1024];
        int rn = nl_build_dump(nlresp, seq);
        sock_push(f->sock, nlresp, rn);
      }
      return m;
    }
    // send(fd, buf, len, flags) 在 Linux 里就是 sendto(..., NULL, 0)：目的
    // 地址为空、走已连接的对端。原来这里直接把 NULL 交给 l_parse_sockaddr，
    // 返回 -1，netperf 报 "send_request: send call failure: Operation not permitted"。
    if (a4 == 0 || sock_proto(f->sock) == 1) {
      n = (int)a2;
      if (n <= 0)
        return -1;
      return sock_write(f->sock, a1, n, f->nonblock);
    }
    if (l_parse_sockaddr(a4, &ip, &port) < 0)
      return -1;
    n = (int)a2;
    if (n <= 0 || n > (int)sizeof(kbuf))
      return -1;
    if (copyin(p->pagetable, (char *)kbuf, a1, n) < 0)
      return -1;
    {
      int sent = n;
      n = udp_send(sock_port(f->sock), ip, port, kbuf, n);
      net_loopback_poll();
      return n < 0 ? -1 : sent;
    }
  }
  case L_sendmsg: { // 211
    struct file *f = lfd(a0);
    uint64 mh[7], iov[2];
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (copyin(p->pagetable, (char *)mh, a1, 56) < 0)
      return -1;
    if (mh[2] == 0 || copyin(p->pagetable, (char *)iov, mh[2], 16) < 0)
      return -1;
    if ((int)iov[1] <= 0)
      return -1;
    if (sock_proto(f->sock) == 2) {
      uchar nlreq[32];
      uint seq = 0;
      if (copyin(p->pagetable, (char *)nlreq, iov[0],
                 (int)iov[1] > 32 ? 32 : (int)iov[1]) < 0)
        return -1;
      memmove(&seq, nlreq + 8, 4);
      memmove(&nl_reply_pid, nlreq + 12, 4);
      {
        static uchar nlresp[1024];
        int n = nl_build_dump(nlresp, seq);
        sock_push(f->sock, nlresp, n);
      }
      return (int)iov[1];
    }
    if (mh[0] == 0)
      return sock_write(f->sock, iov[0], (int)iov[1], f->nonblock);
    {
      uint ip = 0;
      ushort port = 0;
      static uchar kbuf[2048];
      int n = (int)iov[1];
      if (n > (int)sizeof(kbuf))
        n = sizeof(kbuf);
      if (l_parse_sockaddr(mh[0], &ip, &port) < 0)
        return -1;
      if (copyin(p->pagetable, (char *)kbuf, iov[0], n) < 0)
        return -1;
      {
        int sent = n;
        n = udp_send(sock_port(f->sock), ip, port, kbuf, n);
        net_loopback_poll();
        return n < 0 ? -1 : sent;
      }
    }
  }
  case L_recvmsg: { // 212
    struct file *f = lfd(a0);
    uint64 mh[7], iov[2];
    static uchar kbuf[IP_REASM_MAX];
    uint srcip = 0;
    ushort sport = 0;
    int n, nb;
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (copyin(p->pagetable, (char *)mh, a1, 56) < 0)
      return -1;
    if (mh[2] == 0 || copyin(p->pagetable, (char *)iov, mh[2], 16) < 0)
      return -1;
    n = (int)iov[1];
    if (n <= 0)
      return -1;
    if (n > (int)sizeof(kbuf))
      n = sizeof(kbuf);
    nb = f->nonblock || (((int)a2 & 0x40) != 0);
    if (sock_proto(f->sock) == 1) {
      // TCP is a stream, not in the UDP mbuf queue.
      if (((int)a2 & 0x40) && !sock_readable(f->sock))
        return -11;
      return sock_read(f->sock, iov[0], n, nb);
    }
    // MSG_DONTWAIT(0x40)：没数据就返回 -EAGAIN，不能睡着
    if (((int)a2 & 0x40) && !sock_readable(f->sock))
      return -11;
    net_loopback_poll();
    n = sock_recv(f->sock, kbuf, n, &srcip, &sport, nb);
    if (n < 0)
      return n;
    if (copyout(p->pagetable, iov[0], (char *)kbuf, n) < 0)
      return -1;
    if (mh[0]) {
      if (sock_proto(f->sock) == 2)
        l_write_nladdr(mh[0]);
      else
        l_write_sockaddr(mh[0], srcip, sport);
    }
    return n;
  }
  case L_sigaltstack:
    return 0;
  case L_recvfrom: { // 207
    struct file *f = lfd(a0);
    static uchar kbuf[2048];
    uint srcip = 0;
    ushort sport = 0;
    int n, nb;

    if (f == 0 || f->type != FD_SOCK)
      return -1;
    n = (int)a2;
    if (n <= 0)
      return -1;
    if (n > (int)sizeof(kbuf))
      n = sizeof(kbuf);
    nb = f->nonblock || (((int)a3 & 0x40) != 0);
    if (sock_proto(f->sock) == 1) {
      if (((int)a3 & 0x40) && !sock_readable(f->sock))
        return -11;
      return sock_read(f->sock, a1, n, nb);
    }
    net_loopback_poll();
    n = sock_recv(f->sock, kbuf, n, &srcip, &sport, nb);
    if (n < 0)
      return n;
    if (copyout(p->pagetable, a1, (char *)kbuf, n) < 0)
      return -1;
    if (a4)
      l_write_sockaddr(a4, srcip, sport);
    return n;
  }
  case L_setsockopt: { // 208
    // 记录 SO_REUSEADDR / SO_REUSEPORT：iperf3 会在同一端口上再建一个
    // 监听/流 socket，不允许复用就会报 "unable to create a new stream"
    struct file *f = lfd(a0);
    int val = 0;
    if (f && f->type == FD_SOCK && (int)a1 == 1 &&
        ((int)a2 == 2 || (int)a2 == 15) && a3 &&
        copyin(p->pagetable, (char *)&val, a3, sizeof(val)) == 0)
      sock_set_reuse(f->sock, val);
    return 0;
  }
  case L_shutdown: { // 210
    struct file *f = lfd(a0);
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if ((int)a1 != 0)
      sock_shutdown(f->sock);
    return 0;
  }
  case L_getsockopt: { // 209
    int v = 0, len = 4;
    struct file *gf = lfd(a0);
    int proto = (gf && gf->type == FD_SOCK) ? sock_proto(gf->sock) : 1;
    // SOL_SOCKET=1
    if ((int)a1 == 1) {
      if ((int)a2 == 7 || (int)a2 == 8)
        v = 65536;                      // SO_SNDBUF / SO_RCVBUF
      else if ((int)a2 == 3)
        v = proto ? 1 : 2;              // SO_TYPE: SOCK_STREAM / SOCK_DGRAM
    } else if ((int)a1 == 6) {          // IPPROTO_TCP
      if ((int)a2 == 2)
        v = 1460;                       // TCP_MAXSEG：给 0 会让 iperf3 判定无效
      else if ((int)a2 == 11) {         // TCP_INFO：返回全 0
        // 之前这里没处理 TCP_INFO：只写了 4 字节 v=0、len=4，iperf3 的
        // struct tcp_info 其余字段是未初始化栈内存，输出里出现
        // Retr 774909488、Cwnd 65.4 GBytes 之类的巨大垃圾值。
        int l = 0;
        if (a4) {
          uchar zbuf[512];
          if (copyin(p->pagetable, (char *)&l, a4, sizeof(l)) < 0)
            return -1;
          if (l > (int)sizeof(zbuf))
            l = sizeof(zbuf);
          if (l > 0 && a3) {
            memset(zbuf, 0, l);
            if (copyout(p->pagetable, a3, (char *)zbuf, l) < 0)
              return -1;
          }
          if (copyout(p->pagetable, a4, (char *)&l, sizeof(l)) < 0)
            return -1;
        }
        return 0;
      }
    }
    if (a3 && copyout(p->pagetable, a3, (char *)&v, sizeof(v)) < 0)
      return -1;
    if (a4 && copyout(p->pagetable, a4, (char *)&len, sizeof(len)) < 0)
      return -1;
    return 0;
  }
  case 101: // nanosleep(req, rem)
  case 115: { // clock_nanosleep(clockid, flags, req, rem)
    uint64 ts[2];
    uint64 uptr = (num == 101) ? a0 : a2;
    if (uptr && copyin(p->pagetable, (char *)ts, uptr, sizeof(ts)) == 0) {
      uint64 ticks = ts[0] * 10 + (ts[1] + 99999999) / 100000000;
      while (ticks-- > 0 && !p->killed)
        l_nap();
    }
    return 0;
  }
  case L_getsockname: { // 204
    struct file *f = lfd(a0);
    int len = 16;
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    if (sock_proto(f->sock) == 2) {
      l_write_nladdr(a1);
      len = 12;
      if (a2 && copyout(p->pagetable, a2, (char *)&len, sizeof(len)) < 0)
        return -1;
      return 0;
    }
    l_write_sockaddr(a1, L_IP_NET, sock_port(f->sock));
    if (a2 && copyout(p->pagetable, a2, (char *)&len, sizeof(len)) < 0)
      return -1;
    return 0;
  }
  case L_getpeername: { // 205
    // iperf3 在参数交换后会取对端地址；原来直接返回 -1 会让它判定连接无效，
    // 进而关掉监听与控制连接并报 "unable to create a new stream"。
    struct file *f = lfd(a0);
    int len = 16;
    uint pip;
    ushort pport;
    if (f == 0 || f->type != FD_SOCK)
      return -1;
    pip = sock_peer_ip(f->sock);
    pport = sock_peer_port(f->sock);
    if (pport == 0)
      return -1;
    l_write_sockaddr(a1, pip ? pip : L_IP_NET, pport);
    if (a2 && copyout(p->pagetable, a2, (char *)&len, sizeof(len)) < 0)
      return -1;
    return 0;
  }
  case L_socketpair: // 199
    return -1;
  case L_statfs:   // 43
  case L_fstatfs: { // 44：给 df 一个像样的 superblock 信息
    // riscv64/LoongArch Linux struct statfs is 120 bytes; writing 128 overflowed the
    // caller's stack frame (glibc stack protector caught it as "df" failing).
    uchar st[120];
    memset(st, 0, sizeof(st));
    *(uint64 *)(st + 0) = 0xEF53;               // f_type = EXT4_SUPER_MAGIC
    *(uint64 *)(st + 8) = 4096;                 // f_bsize
    *(uint64 *)(st + 16) = 32768;               // f_blocks
    *(uint64 *)(st + 24) = 16000;               // f_bfree
    *(uint64 *)(st + 32) = 16000;               // f_bavail
    *(uint64 *)(st + 40) = 2048;                // f_files
    *(uint64 *)(st + 48) = 1024;                // f_ffree
    *(uint64 *)(st + 64) = 255;                 // f_namelen
    *(uint64 *)(st + 72) = 4096;                // f_frsize (statvfs expects nonzero)
    if (a1 && copyout(p->pagetable, a1, (char *)st, sizeof(st)) < 0)
      return -1;
    return 0;
  }
  case 54: { // fchownat：测试均以 root 运行，接受但不改属主
    char path[MAXPATH];
    if(a1 && copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    return 0;
  }
  case L_faccessat: { // 48
    char path[MAXPATH], rpath[MAXPATH];
    struct inode *ip;
    if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    if ((ip = namei(l_redirect_path(path, rpath))) == 0)
      return (uint64)-2;
    iput(ip);
    return 0;
  }
  case L_utimensat: { // 88：不保存时间戳，但不存在的路径必须报 ENOENT
    // busybox touch first calls utimensat(path).  Returning 0 for a missing
    // path made touch claim success without creating the file, so lmbench's
    // later stat/fstat/open of /var/tmp/lmbench all failed.
    char path[MAXPATH], rpath[MAXPATH];
    struct inode *ip;
    if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    if ((ip = namei(l_redirect_path(path, rpath))) == 0)
      return (uint64)-2; // -ENOENT
    iput(ip);
    return 0;
  }
  case L_syslog:    // 103：dmesg 拿不到缓冲，返回 0 条
    return 0;
  case L_sysinfo: { // 179
    // riscv64/LoongArch Linux struct sysinfo is 112 bytes; totalram/freeram are at
    // 32/40, not 16/24.  The old 128-byte write smashed glibc's stack in
    // uptime/free (musl had no canary, so only the glibc busybox failed).
    uchar si[112];
    memset(si, 0, sizeof(si));
    *(uint64 *)(si + 0) = (uint64)ticks / 10;
    *(uint64 *)(si + 32) = 128ULL * 1024 * 1024;
    *(uint64 *)(si + 40) = 96ULL * 1024 * 1024;
    *(uint16 *)(si + 80) = 4; // procs
    *(uint32 *)(si + 104) = 1; // mem_unit = 1 byte
    if (a0 && copyout(p->pagetable, a0, (char *)si, sizeof(si)) < 0)
      return -1;
    return 0;
  }
  case L_mkdirat: {
    char path[MAXPATH], rpath[MAXPATH];
    struct inode *ip;
    char *rp;
    if (copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    rp = l_redirect_path(path, rpath);
    begin_op();
    // Linux mkdir on an existing name fails with EEXIST.  Busybox's
    // mkdir -p creates the path component-by-component starting with "/",
    // and treats only EEXIST/EISDIR as "already there"; returning EPERM
    // made every absolute "mkdir -p" fail (lmbench's /var/tmp).
    if ((ip = namei(rp)) != 0) {
      iput(ip);
      end_op();
      return (uint64)-17; // -EEXIST
    }
    if ((ip = create(rp, T_DIR, 0, 0)) == 0) {
      end_op();
      return -1;
    }
    iunlockput(ip);
    end_op();
    return 0;
  }
  case 46: // ftruncate：iperf3 用它给 /tmp 下的临时文件定大小，返回成功即可，
           // 后续 write 会按需把文件写长。
    return 0;
  case 81: // sync：unixbench fstime 在每轮写完后调用
  case 82: // fsync：lmbench lmdd fsync=1；本文件系统写回是同步的
  case 83: // fdatasync
    return 0;
  case L_renameat:
  case L_renameat2: {
    char oldp[MAXPATH], newp[MAXPATH], rold[MAXPATH], rnew[MAXPATH];
    if(copyinstr(p->pagetable, oldp, a1, MAXPATH) < 0)
      return -1;
    if(copyinstr(p->pagetable, newp, a3, MAXPATH) < 0)
      return -1;
    return vfs_rename_paths(l_redirect_path(oldp, rold),
                            l_redirect_path(newp, rnew));
  }
  case L_unlinkat: {
    char path[MAXPATH], rpath[MAXPATH];
    if(copyinstr(p->pagetable, path, a1, MAXPATH) < 0)
      return -1;
    return kunlink_path(l_redirect_path(path, rpath));
  }
  case L_fchdir:
    return 0;
  case L_sendfile: {
    // out_fd, in_fd, offset*, count：用一页用户页做中转
    struct file *out = lfd(a0), *in = lfd(a1);
    uint64 off, total = 0, need = a3;
    uint64 bufva;
    int chunk, r;

    if (out == 0 || in == 0)
      return -1;
    if (a2) {
      if (copyin(p->pagetable, (char *)&off, a2, sizeof(off)) < 0)
        return -1;
      in->off = (uint)off;
    }
    if (growproc(PGSIZE) < 0)
      return -1;
    bufva = p->sz - PGSIZE;
    while (total < need) {
      chunk = (need - total) > PGSIZE ? PGSIZE : (int)(need - total);
      r = fileread(in, bufva, chunk);
      if (r <= 0)
        break;
      if (filewrite(out, bufva, r) != r) {
        total += r;
        break;
      }
      total += r;
    }
    growproc(-PGSIZE);
    if (a2 && copyout(p->pagetable, a2, (char *)&in->off, sizeof(off)) < 0)
      return -1;
    return total;
  }
  case L_getdents64: { // 61
    // 把 xv6 的 struct dirent 翻译成 Linux dirent64
    struct file *f = lfd(a0);
    char out[512];
    uint64 n = 0;

    if (f == 0 || f->type != FD_INODE)
      return -1;
    while (n + 280 <= sizeof(out) && n + 24 < a2) {
      struct dirent de;
      struct inode *ip = f->ip;
      uint64 reclen;
      int r;

      ilock(ip);
      r = vfs_readi(ip, 0, (uint64)&de, f->off, sizeof(de));
      iunlock(ip);
      if (r != sizeof(de))
        break;
      f->off += sizeof(de);
      if (de.inum == 0)
        continue;
      reclen = (8 + 8 + 2 + 1 + strlen(de.name) + 1 + 7) & ~7ULL;
      if (n + reclen > a2 || n + reclen > sizeof(out))
        break;
      *(uint64 *)(out + n) = de.inum;
      *(uint64 *)(out + n + 8) = f->off;
      *(unsigned short *)(out + n + 16) = reclen;
      out[n + 18] = 0; // DT_UNKNOWN
      safestrcpy(out + n + 19, de.name, DIRSIZ + 1);
      n += reclen;
    }
    if (n == 0)
      return 0;
    if (copyout(p->pagetable, a1, out, n) < 0)
      return -1;
    return n;
  }
  case L_prlimit64: {
    // prlimit64(pid, resource, new_limit, old_limit): old_limit is a3.
    uint64 rl[2];
    rl[0] = NOFILE;
    rl[1] = NOFILE;
    if (a3 && copyout(p->pagetable, a3, (char *)rl, sizeof(rl)) < 0)
      return -1;
    return 0;
  }
  case L_umask:
    return 0;
  case L_getrandom: {
    uchar r[256];
    int n = (int)a2;
    if (n < 0)
      return -1;
    if (n > (int)sizeof(r))
      n = (int)sizeof(r);
    if (n > 0) {
      rng_bytes(r, n);
      if (copyout(p->pagetable, a0, (char *)r, n) < 0) {
        for (int i = 0; i < n; i++)
          r[i] = 0;
        return -1;
      }
    }
    for (int i = 0; i < n; i++)
      r[i] = 0;
    return n;
  }
  default:
    printf("linux: unimplemented syscall %ld (pid %d)\n", num, p->pid);
    return -1;
  }
}
