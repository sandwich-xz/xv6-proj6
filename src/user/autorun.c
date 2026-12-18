// SPDX-License-Identifier: BSD-2-Clause
// Boot-time runner for the official EXT4 test disk mounted at /mnt.
// It auto-discovers test scripts, runs the known groups in a stable order,
// then runs any additional test scripts it finds, then powers off.
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fs.h"
#include "user/user.h"
#include "kernel/fcntl.h"

#define TICKS_PER_SEC 10

static char *dirs[] = { "/mnt/musl", "/mnt/glibc", "/mnt", 0 };
static char *groups[] = {
  "basic", "busybox", "lua", "libctest", "libcbench",
  "iperf", "netperf", "cyclictest", "lmbench", "unixbench",
  "iozone", "ltp", 0
};

#define MAX_FOUND 32
#define MARKER "OS COMP TEST GROUP"

static char found_name[MAX_FOUND][DIRSIZ + 1];
static int found_group[MAX_FOUND];
static int found_n;

static int
exists(char *p)
{
  int fd = open(p, O_RDONLY);
  if(fd < 0)
    return 0;
  close(fd);
  return 1;
}

static int
has_marker(char *buf, int n)
{
  int ml = strlen(MARKER);

  for(int i = 0; i + ml <= n; i++)
    if(memcmp(buf + i, MARKER, ml) == 0)
      return 1;
  return 0;
}

static int
name_prefix(char *name, char *prefix)
{
  int n = strlen(prefix);

  if(n > DIRSIZ)
    n = DIRSIZ;
  for(int i = 0; i < n; i++)
    if(name[i] != prefix[i])
      return 0;
  return 1;
}

// Enumerate the current directory.  Official script names are longer than
// DIRSIZ, so we probe the truncated name (ext4 lookup resolves it by prefix)
// and verify the file contains an official group marker.
static void
discover(void)
{
  struct dirent de;
  struct stat st;
  char name[DIRSIZ + 1];
  static char probe[1024];
  int dfd, fd, n, i, g, dup;

  found_n = 0;
  dfd = open(".", O_RDONLY);
  if(dfd < 0)
    return;
  while(read(dfd, (char *)&de, sizeof(de)) == sizeof(de)){
    if(de.inum == 0)
      continue;
    memmove(name, de.name, DIRSIZ);
    name[DIRSIZ] = 0;
    if(name[0] == '.')
      continue;
    dup = 0;
    for(i = 0; i < found_n; i++)
      if(strcmp(found_name[i], name) == 0)
        dup = 1;
    if(dup)
      continue;
    fd = open(name, O_RDONLY);
    if(fd < 0)
      continue;
    if(fstat(fd, &st) < 0 || st.type != T_FILE){
      close(fd);
      continue;
    }
    n = read(fd, probe, sizeof(probe));
    close(fd);
    if(n <= 0 || !has_marker(probe, n))
      continue;
    if(found_n >= MAX_FOUND)
      continue;
    memmove(found_name[found_n], name, DIRSIZ + 1);
    found_group[found_n] = -1;
    for(g = 0; groups[g]; g++){
      if(name_prefix(name, groups[g])){
        found_group[found_n] = g;
        break;
      }
    }
    found_n++;
  }
  close(dfd);
}

static void
build_script(char *dst, char *group)
{
  int n = 0;
  char *s = group;
  while(*s && n < 60)
    dst[n++] = *s++;
  char *suf = "_testcode.sh";
  while(*suf && n < 63)
    dst[n++] = *suf++;
  dst[n] = 0;
}

static int
timeout_ticks(char *group)
{
  int secs = 600;

  if(strcmp(group, "libctest") == 0)
    secs = 2400;
  else if(strcmp(group, "lmbench") == 0)
    secs = 3600;
  else if(strcmp(group, "unixbench") == 0)
    secs = 1800;
  else if(strcmp(group, "iozone") == 0)
    secs = 1200;
  else if(strcmp(group, "iperf") == 0 || strcmp(group, "netperf") == 0 ||
          strcmp(group, "ltp") == 0)
    secs = 300;
  return secs * TICKS_PER_SEC;
}

static int
run_one(char *script, char *group)
{
  int spid, wpid, status, wstatus, r;
  int timedout = 0;
  int limit = timeout_ticks(group);
  int start = uptime();

  printf("autorun: running %s\n", script);
  spid = fork();
  if(spid < 0){
    printf("autorun: fork failed for %s\n", script);
    return -1;
  }
  if(spid == 0){
    char *argv[4];
    argv[0] = "busybox";
    argv[1] = "sh";
    argv[2] = script;
    argv[3] = 0;
    if(exists("./busybox"))
      exec("./busybox", argv);
    if(exists("/mnt/musl/busybox"))
      exec("/mnt/musl/busybox", argv);
    if(exists("/mnt/glibc/busybox"))
      exec("/mnt/glibc/busybox", argv);
    if(exists("/mnt/busybox"))
      exec("/mnt/busybox", argv);
    printf("autorun: busybox not found for %s\n", script);
    exit(42);
  }

  wpid = fork();
  if(wpid == 0){
    if(pause(limit) == 0)
      kill(spid);
    exit(0);
  }

  status = 0;
  for(;;){
    r = wait(&status);
    if(r == spid)
      break;
    if(wpid > 0 && r == wpid){
      timedout = 1;
      break;
    }
    if(r < 0)
      break;
  }

  // The xv6 kill in the watchdog can make the shell exit a moment before the
  // watchdog itself.  In that race wait() returns the shell first, so also
  // classify a killed shell near the deadline as a timeout.
  if(!timedout && status == -1 && uptime() - start >= limit - 1)
    timedout = 1;

  if(timedout){
    printf("autorun: %s timed out\n", script);
    kill(spid);
    if(wpid > 0)
      wait(&wstatus);
    while(wait(&wstatus) > 0)
      ;
  } else {
    if(wpid > 0){
      kill(wpid);
      wait(&wstatus);
    }
  }
  printf("autorun: done %s timedout=%d status=%d\n", script, timedout, status);
  return timedout ? -1 : 0;
}

int
main(void)
{
  int d, g, i, did;

  for(d = 0; dirs[d]; d++){
    if(chdir(dirs[d]) < 0)
      continue;
    printf("autorun: scanning %s\n", dirs[d]);
    discover();
    if(found_n)
      printf("autorun: discovered %d scripts in %s\n", found_n, dirs[d]);
    for(g = 0; groups[g]; g++){
      did = 0;
      for(i = 0; i < found_n; i++){
        if(found_group[i] == g){
          run_one(found_name[i], groups[g]);
          did = 1;
        }
      }
      if(!did){
        char script[64];
        build_script(script, groups[g]);
        if(exists(script))
          run_one(script, groups[g]);
      }
    }
    for(i = 0; i < found_n; i++)
      if(found_group[i] < 0)
        run_one(found_name[i], "unknown");
  }
  printf("autorun: all test scripts finished\n");
  poweroff();
  exit(0);
}
