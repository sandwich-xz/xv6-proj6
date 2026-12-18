#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

void main();

// entry.S needs one stack per CPU.
__attribute__ ((aligned (16))) char stack0[4096 * NCPU];
int boot_hart = -1;

// OpenSBI's SBI v0.2 TIME extension: a7=0x54494d45, a6=0, a0=stime.
// Used instead of directly programming stimecmp, because S-mode is not
// guaranteed to have the Sstc extension (menvcfg.STCE is owned by M-mode).
void
sbi_set_timer(uint64 stime)
{
  register uint64 a0 asm("a0") = stime;
  register uint64 a6 asm("a6") = 0;
  register uint64 a7 asm("a7") = 0x54494d45;
  asm volatile("ecall" : "+r" (a0) : "r" (a6), "r" (a7) : "memory");
}

// OpenSBI enters the kernel directly in supervisor mode; skip M-mode setup.
void
start_s(uint64 hartid)
{
  __sync_bool_compare_and_swap(&boot_hart, -1, (int)hartid);

  // no paging yet.
  w_satp(0);

  // receive supervisor timer and external interrupts.
  w_sie(r_sie() | SIE_SEIE | SIE_STIE);

  // ask for the very first timer interrupt.
  sbi_set_timer(r_time() + 1000000);

  main();
}
