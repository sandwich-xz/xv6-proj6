// SPDX-License-Identifier: BSD-2-Clause
// Boot-time runner for the official EXT4 test disk mounted at /mnt.
// It runs each known official test script serially, with a watchdog,
// then powers the machine off.  If no test disk was mounted, init does
// not start this program.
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

static int
exists(char *p)
{
  int fd = open(p, O_RDONLY);
  if(fd < 0)
    return 0;
  close(fd);
  return 1;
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
  int d, g;

  for(d = 0; dirs[d]; d++){
    if(chdir(dirs[d]) < 0)
      continue;
    printf("autorun: scanning %s\n", dirs[d]);
    for(g = 0; groups[g]; g++){
      char script[64];
      build_script(script, groups[g]);
      if(!exists(script))
        continue;
      run_one(script, groups[g]);
    }
  }
  printf("autorun: all test scripts finished\n");
  poweroff();
  exit(0);
}
