// Native /bin/cp applet for scripts that call plain `cp`.
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  char buf[1024];
  int s, d, n;

  if(argc < 3){
    fprintf(2, "usage: cp src dst\n");
    exit(1);
  }
  s = open(argv[1], O_RDONLY);
  if(s < 0){
    fprintf(2, "cp: cannot open %s\n", argv[1]);
    exit(1);
  }
  d = open(argv[2], O_WRONLY | O_CREATE | O_TRUNC);
  if(d < 0){
    fprintf(2, "cp: cannot create %s\n", argv[2]);
    close(s);
    exit(1);
  }
  while((n = read(s, buf, sizeof(buf))) > 0){
    if(write(d, buf, n) != n){
      fprintf(2, "cp: write failed\n");
      close(s);
      close(d);
      exit(1);
    }
  }
  close(s);
  close(d);
  exit(n < 0 ? 1 : 0);
}
