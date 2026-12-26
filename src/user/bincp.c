// Native /bin/cp applet for scripts that call plain `cp`.
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  char buf[1024], dst[128];
  struct stat st;
  char *base, *name;
  int s, d, n, i, j;

  if(argc < 3){
    fprintf(2, "usage: cp src dst\n");
    exit(1);
  }
  name = argv[2];
  // Like Linux cp: if dst is an existing directory, copy into dst/basename(src).
  if(stat(argv[2], &st) == 0 && st.type == T_DIR){
    base = argv[1];
    for(i = 0; argv[1][i]; i++)
      if(argv[1][i] == '/')
        base = argv[1] + i + 1;
    i = 0;
    while(argv[2][i] && i < (int)sizeof(dst) - 2){
      dst[i] = argv[2][i];
      i++;
    }
    if(i > 0 && dst[i-1] != '/')
      dst[i++] = '/';
    for(j = 0; base[j] && i < (int)sizeof(dst) - 1; j++)
      dst[i++] = base[j];
    dst[i] = 0;
    name = dst;
  }
  s = open(argv[1], O_RDONLY);
  if(s < 0){
    fprintf(2, "cp: cannot open %s\n", argv[1]);
    exit(1);
  }
  d = open(name, O_WRONLY | O_CREATE | O_TRUNC);
  if(d < 0){
    fprintf(2, "cp: cannot create %s\n", name);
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
