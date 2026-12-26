//
// Console input and output, to the uart.
// Reads are line at a time.
// Implements special input characters:
//   newline -- end of line
//   control-h -- backspace
//   control-u -- kill line
//   control-d -- end of file
//   control-p -- print process list
//

#include <stdarg.h>

#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
// /dev/urandom、/dev/null 的实现放在文件末尾，这里先声明。
int urandomread(int, uint64, int);
int urandomwrite(int, uint64, int);
int nullread(int, uint64, int);
int nullwrite(int, uint64, int);
int zeroread(int, uint64, int);
int zerowrite(int, uint64, int);
#include "fs.h"
#include "file.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"
#include "proc.h"

#define BACKSPACE 0x100
#define C(x)  ((x)-'@')  // Control-x

//
// send one character to the uart.
// called by printf(), and to echo input characters,
// but not from write().
//
void
consputc(int c)
{
  if(c == BACKSPACE){
    // if the user typed backspace, overwrite with a space.
    uartputc_sync('\b'); uartputc_sync(' '); uartputc_sync('\b');
  } else {
    uartputc_sync(c);
  }
}

struct {
  struct spinlock lock;
  
  // input
#define INPUT_BUF_SIZE 128
  char buf[INPUT_BUF_SIZE];
  uint r;  // Read index
  uint w;  // Write index
  uint e;  // Edit index
} cons;

//
// user write()s to the console go here.
//
int
consolewrite(int user_src, uint64 src, int n)
{
  char buf[32];
  int i = 0;

  while(i < n){
    int nn = sizeof(buf);
    if(nn > n - i)
      nn = n - i;
    if(either_copyin(buf, user_src, src+i, nn) == -1)
      break;
    uartwrite(buf, nn);
    i += nn;
  }

  return i;
}

//
// user read()s from the console go here.
// copy (up to) a whole input line to dst.
// user_dist indicates whether dst is a user
// or kernel address.
//
int
consoleread(int user_dst, uint64 dst, int n)
{
  uint target;
  int c;
  char cbuf;

  target = n;
  acquire(&cons.lock);
  while(n > 0){
    // wait until interrupt handler has put some
    // input into cons.buffer.
    while(cons.r == cons.w){
      if(killed(myproc())){
        release(&cons.lock);
        return -1;
      }
      sleep(&cons.r, &cons.lock);
    }

    c = cons.buf[cons.r++ % INPUT_BUF_SIZE];

    if(c == C('D')){  // end-of-file
      if(n < target){
        // Save ^D for next time, to make sure
        // caller gets a 0-byte result.
        cons.r--;
      }
      break;
    }

    // copy the input byte to the user-space buffer.
    cbuf = c;
    if(either_copyout(user_dst, dst, &cbuf, 1) == -1)
      break;

    dst++;
    --n;

    if(c == '\n'){
      // a whole line has arrived, return to
      // the user-level read().
      break;
    }
  }
  release(&cons.lock);

  return target - n;
}

//
// the console input interrupt handler.
// uartintr() calls this for input character.
// do erase/kill processing, append to cons.buf,
// wake up consoleread() if a whole line has arrived.
//
void
consoleintr(int c)
{
  acquire(&cons.lock);

  switch(c){
  case C('P'):  // Print process list.
    procdump();
    break;
  case C('U'):  // Kill line.
    while(cons.e != cons.w &&
          cons.buf[(cons.e-1) % INPUT_BUF_SIZE] != '\n'){
      cons.e--;
      consputc(BACKSPACE);
    }
    break;
  case C('H'): // Backspace
  case '\x7f': // Delete key
    if(cons.e != cons.w){
      cons.e--;
      consputc(BACKSPACE);
    }
    break;
  default:
    if(c != 0 && cons.e-cons.r < INPUT_BUF_SIZE){
      c = (c == '\r') ? '\n' : c;

      // echo back to the user.
      consputc(c);

      // store for consumption by consoleread().
      cons.buf[cons.e++ % INPUT_BUF_SIZE] = c;

      if(c == '\n' || c == C('D') || cons.e-cons.r == INPUT_BUF_SIZE){
        // wake up consoleread() if a whole line (or end-of-file)
        // has arrived.
        cons.w = cons.e;
        wakeup(&cons.r);
      }
    }
    break;
  }
  
  release(&cons.lock);
}

void
consoleinit(void)
{
  initlock(&cons.lock, "cons");

  uartinit();

  // connect read and write system calls
  // to consoleread and consolewrite.
  devsw[CONSOLE].read = consoleread;
  devsw[CONSOLE].write = consolewrite;
  devsw[URANDOM].read = urandomread;
  devsw[URANDOM].write = urandomwrite;
  devsw[NULLDEV].read = nullread;
  devsw[NULLDEV].write = nullwrite;
  devsw[ZERO].read = zeroread;
  devsw[ZERO].write = zerowrite;
}

// /dev/urandom 与 /dev/null：Linux 程序（iperf3 等）启动时要读随机数、写空设备。
static uint urand_state = 0x9e3779b9;

int
urandomread(int user_dst, uint64 dst, int n)
{
  uchar buf[64];
  int tot = 0;

  while (tot < n) {
    int m = (n - tot) > (int)sizeof(buf) ? (int)sizeof(buf) : (n - tot);
    for (int i = 0; i < m; i++) {
      urand_state = urand_state * 1103515245 + 12345;
      buf[i] = (urand_state >> 16) & 0xff;
    }
    if (either_copyout(user_dst, dst + tot, (char *)buf, m) < 0)
      break;
    tot += m;
  }
  return tot;
}

int
urandomwrite(int user_src, uint64 src, int n)
{
  return n;
}

int
nullread(int user_dst, uint64 dst, int n)
{
  return 0;
}

int
nullwrite(int user_src, uint64 src, int n)
{
  return n;
}

// /dev/zero: reads return zeros, writes are discarded.
int
zeroread(int user_dst, uint64 dst, int n)
{
  uchar buf[64];
  int tot = 0, m;

  memset(buf, 0, sizeof(buf));
  while(tot < n){
    m = n - tot;
    if(m > (int)sizeof(buf))
      m = sizeof(buf);
    if(copyout(myproc()->pagetable, dst + tot, (char *)buf, m) < 0)
      break;
    tot += m;
  }
  return tot;
}

int
zerowrite(int user_src, uint64 src, int n)
{
  return n;
}
