// init: The initial user-level program

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/spinlock.h"
#include "kernel/sleeplock.h"
#include "kernel/fs.h"
#include "kernel/file.h"
#include "user/user.h"
#include "kernel/fcntl.h"

char *argv[] = { "sh", 0 };

int
main(void)
{
  int pid, wpid;

  if(open("console", O_RDWR) < 0){
    mknod("console", CONSOLE, 0);
    open("console", O_RDWR);
  }
  dup(0);  // stdout
  dup(0);  // stderr

  // Linux 程序常见依赖：/dev/urandom、/dev/null
  mkdir("/dev");
  mknod("/dev/urandom", URANDOM, 0);
  mknod("/dev/random", URANDOM, 0);
  mknod("/dev/null", NULLDEV, 0);
  mknod("/dev/zero", ZERO, 0);
  // busybox hwclock 打开 /dev/rtc（其次 /dev/rtc0）并 ioctl(RTC_RD_TIME)
  mknod("/dev/rtc", RTC, 0);
  mknod("/dev/rtc0", RTC, 0);
  // 临时目录：iperf3 建流时会 mkstemp("/tmp/iperf3.XXXXXX")，
  // 没有 /tmp 就会报 "unable to create a new stream"
  mkdir("/tmp");
  // netserver's child redirects its debug output to /var/log/netserver.debug_*.
  mkdir("/var");
  mkdir("/var/log");
  // Linux test scripts assume a conventional /bin in PATH.  The official
  // test image has busybox in /mnt/musl or /mnt/glibc but no /bin; provide
  // the few plain commands those scripts call directly.
  mkdir("/bin");
  link("/binsleep", "/bin/sleep");
  link("/bincp", "/bin/cp");
  link("/binbasename", "/bin/basename");
  link("/bintrue", "/bin/true");
  link("/binfalse", "/bin/false");
  link("/ls", "/bin/ls"); // busybox `which ls` probes PATH
  // glibc getaddrinfo 对纯数字地址也要查 NSS：/etc/nsswitch.conf 走 files，
  // 再读 /etc/hosts。没有这两个文件时 getaddrinfo("127.0.0.1") 会返回
  // EAI_NONAME，netperf 直接报 "could not resolve host"。
  mkdir("/etc");
  {
    int f = open("/etc/nsswitch.conf", O_CREATE | O_WRONLY | O_TRUNC);
    if (f >= 0) { write(f, "hosts: files\n", 13); close(f); }
    f = open("/etc/hosts", O_CREATE | O_WRONLY | O_TRUNC);
    if (f >= 0) { write(f, "127.0.0.1\tlocalhost\n", 20); close(f); }
    f = open("/etc/resolv.conf", O_CREATE | O_WRONLY | O_TRUNC);
    if (f >= 0) { write(f, "nameserver 127.0.0.1\n", 20); close(f); }
    // netperf 的 enable_enobufs 会 getprotobyname("tcp"/"udp")，走 /etc/protocols
    f = open("/etc/protocols", O_CREATE | O_WRONLY | O_TRUNC);
    if (f >= 0) { write(f, "ip\t0\tIP\ntcp\t6\tTCP\nudp\t17\tUDP\n", 30); close(f); }
    f = open("/etc/services", O_CREATE | O_WRONLY | O_TRUNC);
    if (f >= 0) { write(f, "discard\t9/tcp\n", 14); close(f); }
  }

  // Minimal static /proc tree for busybox df/ps/free.  We do not have a
  // dynamic procfs yet, but these tools only need mount/meminfo text and an
  // empty scan for numeric process directories.
  mkdir("/proc");
  {
    int f = open("/proc/mounts", O_CREATE | O_WRONLY | O_TRUNC);
    char *m = "rootfs / rootfs rw 0 0\n/dev/root / ext4 rw 0 0\n/dev/vda /mnt ext4 rw 0 0\n";
    if (f >= 0) { write(f, m, strlen(m)); close(f); }
    f = open("/proc/meminfo", O_CREATE | O_WRONLY | O_TRUNC);
    m = "MemTotal:        131072 kB\nMemFree:          98304 kB\nMemAvailable:     98304 kB\nBuffers:              0 kB\nCached:               0 kB\nSwapTotal:            0 kB\nSwapFree:             0 kB\n";
    if (f >= 0) { write(f, m, strlen(m)); close(f); }
    f = open("/proc/swaps", O_CREATE | O_WRONLY | O_TRUNC);
    m = "Filename\t\t\t\tType\t\tSize\tUsed\tPriority\n";
    if (f >= 0) { write(f, m, strlen(m)); close(f); }
    f = open("/proc/uptime", O_CREATE | O_WRONLY | O_TRUNC);
    m = "0.00 0.00\n";
    if (f >= 0) { write(f, m, strlen(m)); close(f); }
  }

  // Official evaluation image: an EXT4 test disk is attached; mount it and
  // let /autorun run the official test scripts before falling back to a shell.
  mkdir("/mnt");
  if(mount("ext4", "/mnt", 4) == 0){
    printf("init: mounted ext4 at /mnt\n");
    // Linux 测例的 /var/tmp 由内核重定向到这里（ext4 空间大）。
    // 选 /mnt/musl 而不是 ext4 根目录：LA 官方盘根目录带 extent 且已满，
    // e4_dir_add 无法给它加目录项；/mnt/musl 已被 busybox 测试证明可写。
    mkdir("/mnt/musl/var");
    mkdir("/mnt/musl/var/tmp");
    int apid = fork();
    if(apid == 0){
      char *aargv[] = { "autorun", 0 };
      exec("autorun", aargv);
      printf("init: exec autorun failed\n");
      exit(1);
    }
    if(apid > 0){
      int wpid;
      for(;;){
        wpid = wait((int *)0);
        if(wpid == apid || wpid < 0)
          break;
      }
    }
  }

  for(;;){
    printf("init: starting sh\n");
    pid = fork();
    if(pid < 0){
      printf("init: fork failed\n");
      exit(1);
    }
    if(pid == 0){
      exec("sh", argv);
      printf("init: exec sh failed\n");
      exit(1);
    }

    for(;;){
      // this call to wait() returns if the shell exits,
      // or if a parentless process exits.
      wpid = wait((int *) 0);
      if(wpid == pid){
        // the shell exited; restart it.
        break;
      } else if(wpid < 0){
        printf("init: wait returned an error\n");
        exit(1);
      } else {
        // it was a parentless process; do nothing.
      }
    }
  }
}
