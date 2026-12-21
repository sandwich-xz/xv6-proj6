// Native /bin/basename applet for scripts that use `basename $file`.
#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  char *s, *base;

  if(argc < 2)
    exit(1);
  s = argv[1];
  base = s;
  for(char *p = s; *p; p++)
    if(*p == '/')
      base = p + 1;
  if(*base == 0 && base != s){
    // Strip trailing slashes like basename(1).
    char *end = base - 1;
    while(end > s && *end == '/')
      end--;
    char *start = end;
    while(start > s && *(start - 1) != '/')
      start--;
    *end = 0;
    base = start;
  }
  printf("%s\n", base);
  exit(0);
}
