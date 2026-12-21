// Native /bin/sleep applet for Linux busybox/test scripts.
// Busybox ash builds with a default PATH that includes /bin, but the official
// test image has no /bin.  init links this small program into /bin/sleep.
#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  int sec;

  if(argc < 2)
    exit(1);
  sec = atoi(argv[1]);
  if(sec < 0)
    sec = 0;
  pause(sec * 10); // xv6 ticks are 10 Hz
  exit(0);
}
