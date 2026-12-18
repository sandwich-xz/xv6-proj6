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

// SBI HSM: bring the other harts into our _entry after the boot hart
// finishes its one-time setup.  OpenSBI leaves non-boot harts stopped.
static uint64
sbi_hart_start(uint64 hartid, uint64 start_addr, uint64 opaque)
{
  register uint64 a0 asm("a0") = hartid;
  register uint64 a1 asm("a1") = start_addr;
  register uint64 a2 asm("a2") = opaque;
  register uint64 a6 asm("a6") = 0;
  register uint64 a7 asm("a7") = 0x48534D;
  asm volatile("ecall" : "+r"(a0)
               : "r"(a1), "r"(a2), "r"(a6), "r"(a7) : "memory");
  return a0;
}

void
start_secondary_harts(void)
{
  extern void _entry(void);
  int self = cpuid();

  for(int i = 0; i < NCPU; i++){
    if(i == self)
      continue;
    sbi_hart_start((uint64)i, (uint64)_entry, 0);
  }
}
