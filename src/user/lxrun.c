// 以 Linux execve 启动程序（默认 busybox）。用法：
//   lxrun                       -> busybox sh /mnt/t1.sh
//   lxrun /mnt/basic/brk        -> 直接跑测试二进制
//   lxrun /mnt/busybox sh a.sh  -> 跑脚本
#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  static char *def[] = { "sh", "/mnt/t1.sh", 0 };
  char *args[8];
  char *prog;
  long r;
  int i;

  if (argc >= 2) {
    prog = argv[1];
    for (i = 1; i < argc && i < 8; i++)
      args[i - 1] = argv[i];
    args[i - 1] = 0;
  } else {
    prog = "/mnt/busybox";
    for (i = 0; def[i]; i++)
      args[i] = def[i];
    args[i] = 0;
  }

  asm volatile("li a7, 221\n\t"
               "mv a0, %1\n\t"
               "mv a1, %2\n\t"
               "li a2, 0\n\t"
               "ecall\n\t"
               "mv %0, a0"
               : "=r"(r)
               : "r"(prog), "r"(args)
               : "a0", "a1", "a2", "a7");
  printf("lxrun: execve returned %ld\n", r);
  exit(0);
}
