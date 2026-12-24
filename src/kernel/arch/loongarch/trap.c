#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "loongarch.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "net.h"

struct spinlock tickslock;
uint ticks;

void kernelvec();
void uservec();
void handle_tlbr();
void handle_merr();
void usertrapret(void);
void userret(uint64, uint64);

extern int devintr();

#define LA_ECODE_PIL 0x1
#define LA_ECODE_PIS 0x2
#define LA_ECODE_PIF 0x3
#define LA_ECODE_PME 0x4
#define LA_ECODE_PPI 0x7
#define LA_ECODE_ADE 0x8
#define LA_ECODE_SYS 0xb

static int
la_page_fault(uint32 ecode, int *read)
{
  if(ecode == LA_ECODE_PIL){
    *read = 1;
    return 1;
  }
  if(ecode == LA_ECODE_PIS){
    *read = 0;
    return 1;
  }
  if(ecode == LA_ECODE_PIF || ecode == LA_ECODE_PME ||
     ecode == LA_ECODE_PPI || ecode == LA_ECODE_ADE){
    *read = ecode == LA_ECODE_PIF;
    return 1;
  }
  return 0;
}

void
trapinit(void)
{
  initlock(&tickslock, "time");
  uint32 ecfg = ( 0U << CSR_ECFG_VS_SHIFT ) | HWI_VEC | TI_VEC;
  uint64 tcfg = 0x1000000UL | CSR_TCFG_EN | CSR_TCFG_PER;
  w_csr_ecfg(ecfg);
  w_csr_tcfg(tcfg);
  w_csr_eentry((uint64)kernelvec);
  w_csr_tlbrentry((uint64)handle_tlbr);
  w_csr_merrentry((uint64)handle_merr);
  intr_on();
}

void
trapinithart(void)
{
  // user programs (musl/glibc/Lua) and libgcc_s use the FPU/LSX unit.
  w_csr_euen(r_csr_euen() | EUEN_FPE | EUEN_SXE);
  // trapinit() only runs on the boot hart.  Each hart has its own exception
  // entry CSRs; deferring them left secondary harts with TLBRENTRY=0.  The
  // first TLB refill while touching their high kernel stack then jumped to
  // address 0 while still holding the process lock, wedging every hart.
  w_csr_eentry((uint64)kernelvec);
  w_csr_tlbrentry((uint64)handle_tlbr);
  w_csr_merrentry((uint64)handle_merr);
}


// LoongArch user FPU(f0-f31/fcsr0) and LSX(v0-v31) are enabled (EUEN_FPE|EUEN_SXE).
// A hart has only one register bank, so save on user->kernel and restore on
// kernel->user, otherwise preemptive switches clobber them across processes.
static void
fpsave(struct proc *p)
{
  uint64 cs;
  asm volatile("movfcsr2gr %0, $fcsr0" : "=r"(cs));
  p->fcsr = cs;
  asm volatile(
    "fst.d $f0, %0, 0\n"
    "fst.d $f1, %0, 8\n"
    "fst.d $f2, %0, 16\n"
    "fst.d $f3, %0, 24\n"
    "fst.d $f4, %0, 32\n"
    "fst.d $f5, %0, 40\n"
    "fst.d $f6, %0, 48\n"
    "fst.d $f7, %0, 56\n"
    "fst.d $f8, %0, 64\n"
    "fst.d $f9, %0, 72\n"
    "fst.d $f10, %0, 80\n"
    "fst.d $f11, %0, 88\n"
    "fst.d $f12, %0, 96\n"
    "fst.d $f13, %0, 104\n"
    "fst.d $f14, %0, 112\n"
    "fst.d $f15, %0, 120\n"
    "fst.d $f16, %0, 128\n"
    "fst.d $f17, %0, 136\n"
    "fst.d $f18, %0, 144\n"
    "fst.d $f19, %0, 152\n"
    "fst.d $f20, %0, 160\n"
    "fst.d $f21, %0, 168\n"
    "fst.d $f22, %0, 176\n"
    "fst.d $f23, %0, 184\n"
    "fst.d $f24, %0, 192\n"
    "fst.d $f25, %0, 200\n"
    "fst.d $f26, %0, 208\n"
    "fst.d $f27, %0, 216\n"
    "fst.d $f28, %0, 224\n"
    "fst.d $f29, %0, 232\n"
    "fst.d $f30, %0, 240\n"
    "fst.d $f31, %0, 248\n"
    : : "r"(p->fp) : "memory");
  asm volatile(
    "vst $vr0, %0, 0\n"
    "vst $vr1, %0, 16\n"
    "vst $vr2, %0, 32\n"
    "vst $vr3, %0, 48\n"
    "vst $vr4, %0, 64\n"
    "vst $vr5, %0, 80\n"
    "vst $vr6, %0, 96\n"
    "vst $vr7, %0, 112\n"
    "vst $vr8, %0, 128\n"
    "vst $vr9, %0, 144\n"
    "vst $vr10, %0, 160\n"
    "vst $vr11, %0, 176\n"
    "vst $vr12, %0, 192\n"
    "vst $vr13, %0, 208\n"
    "vst $vr14, %0, 224\n"
    "vst $vr15, %0, 240\n"
    "vst $vr16, %0, 256\n"
    "vst $vr17, %0, 272\n"
    "vst $vr18, %0, 288\n"
    "vst $vr19, %0, 304\n"
    "vst $vr20, %0, 320\n"
    "vst $vr21, %0, 336\n"
    "vst $vr22, %0, 352\n"
    "vst $vr23, %0, 368\n"
    "vst $vr24, %0, 384\n"
    "vst $vr25, %0, 400\n"
    "vst $vr26, %0, 416\n"
    "vst $vr27, %0, 432\n"
    "vst $vr28, %0, 448\n"
    "vst $vr29, %0, 464\n"
    "vst $vr30, %0, 480\n"
    "vst $vr31, %0, 496\n"
    : : "r"(p->vs) : "memory");
}

static void
fprestore(struct proc *p)
{
  asm volatile(
    "fld.d $f0, %0, 0\n"
    "fld.d $f1, %0, 8\n"
    "fld.d $f2, %0, 16\n"
    "fld.d $f3, %0, 24\n"
    "fld.d $f4, %0, 32\n"
    "fld.d $f5, %0, 40\n"
    "fld.d $f6, %0, 48\n"
    "fld.d $f7, %0, 56\n"
    "fld.d $f8, %0, 64\n"
    "fld.d $f9, %0, 72\n"
    "fld.d $f10, %0, 80\n"
    "fld.d $f11, %0, 88\n"
    "fld.d $f12, %0, 96\n"
    "fld.d $f13, %0, 104\n"
    "fld.d $f14, %0, 112\n"
    "fld.d $f15, %0, 120\n"
    "fld.d $f16, %0, 128\n"
    "fld.d $f17, %0, 136\n"
    "fld.d $f18, %0, 144\n"
    "fld.d $f19, %0, 152\n"
    "fld.d $f20, %0, 160\n"
    "fld.d $f21, %0, 168\n"
    "fld.d $f22, %0, 176\n"
    "fld.d $f23, %0, 184\n"
    "fld.d $f24, %0, 192\n"
    "fld.d $f25, %0, 200\n"
    "fld.d $f26, %0, 208\n"
    "fld.d $f27, %0, 216\n"
    "fld.d $f28, %0, 224\n"
    "fld.d $f29, %0, 232\n"
    "fld.d $f30, %0, 240\n"
    "fld.d $f31, %0, 248\n"
    : : "r"(p->fp) : "memory");
  asm volatile(
    "vld $vr0, %0, 0\n"
    "vld $vr1, %0, 16\n"
    "vld $vr2, %0, 32\n"
    "vld $vr3, %0, 48\n"
    "vld $vr4, %0, 64\n"
    "vld $vr5, %0, 80\n"
    "vld $vr6, %0, 96\n"
    "vld $vr7, %0, 112\n"
    "vld $vr8, %0, 128\n"
    "vld $vr9, %0, 144\n"
    "vld $vr10, %0, 160\n"
    "vld $vr11, %0, 176\n"
    "vld $vr12, %0, 192\n"
    "vld $vr13, %0, 208\n"
    "vld $vr14, %0, 224\n"
    "vld $vr15, %0, 240\n"
    "vld $vr16, %0, 256\n"
    "vld $vr17, %0, 272\n"
    "vld $vr18, %0, 288\n"
    "vld $vr19, %0, 304\n"
    "vld $vr20, %0, 320\n"
    "vld $vr21, %0, 336\n"
    "vld $vr22, %0, 352\n"
    "vld $vr23, %0, 368\n"
    "vld $vr24, %0, 384\n"
    "vld $vr25, %0, 400\n"
    "vld $vr26, %0, 416\n"
    "vld $vr27, %0, 432\n"
    "vld $vr28, %0, 448\n"
    "vld $vr29, %0, 464\n"
    "vld $vr30, %0, 480\n"
    "vld $vr31, %0, 496\n"
    : : "r"(p->vs) : "memory");
  asm volatile("movgr2fcsr $fcsr0, %0" : : "r"(p->fcsr));
}

void
usertrap(void)
{
  int which_dev = 0;
  uint32 ecode;
  int read = 0;

  if((r_csr_prmd() & PRMD_PPLV) == 0)
    panic("usertrap: not from user mode");

  w_csr_eentry((uint64)kernelvec);

  struct proc *p = myproc();

  fpsave(p);

  p->trapframe->era = r_csr_era();
  ecode = (r_csr_estat() & CSR_ESTAT_ECODE) >> 16;
  
  if(ecode == LA_ECODE_SYS){
    if(p->killed)
      kexit(-1);

    p->trapframe->era += 4;

    intr_on();

    syscall();
  } else if((which_dev = devintr()) != 0){
  } else if(la_page_fault(ecode, &read) &&
            vmfault(p->pagetable, r_csr_badv(), read) != 0){
  } else {
    printf("usertrap(): unexpected trapcause %x pid=%d\n", r_csr_estat(), p->pid);
    printf("            era=0x%lx badv=0x%lx badi=0x%x sp=0x%lx crmd=0x%x prmd=0x%x\n",
           r_csr_era(), r_csr_badv(), r_csr_badi(), p->trapframe->sp,
           r_csr_crmd(), r_csr_prmd());
    p->killed = 1;
  }

  if(p->killed)
    kexit(-1);

  if(which_dev == 2)
    yield();

  sigdeliver(p);

  usertrapret();
}

void
usertrapret(void)
{
  struct proc *p = myproc();

  intr_off();

  w_csr_eentry((uint64)uservec);

  p->trapframe->kernel_pgdl = r_csr_pgdl();         // kernel page table
  p->trapframe->kernel_sp = p->kstack + KSTACKSIZE; // process's kernel stack
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp();         // hartid for cpuid()

  uint32 x = r_csr_prmd();
  x |= PRMD_PPLV; // set PPLV to 3 for user mode
  x |= PRMD_PIE; // enable interrupts in user mode
  w_csr_prmd(x);

  w_csr_era(p->trapframe->era);

  fprestore(p);

  volatile uint64 pgdl = (uint64)(p->pagetable);

  userret(TRAPFRAME, pgdl);
}

void 
kerneltrap()
{
  int which_dev = 0;
  uint64 era = r_csr_era();
  uint64 prmd = r_csr_prmd();
  
  if((prmd & PRMD_PPLV) != 0)
    panic("kerneltrap: not from privilege0");
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  if((which_dev = devintr()) == 0){
    printf("estat %x\n", r_csr_estat());
    printf("era=0x%lx eentry=0x%lx badv=0x%lx crmd=0x%x prmd=0x%x\n",
           r_csr_era(), r_csr_eentry(), r_csr_badv(), r_csr_crmd(), r_csr_prmd());
    panic("kerneltrap");
  }

  if(which_dev == 2 && myproc() != 0 && myproc()->state == RUNNING)
    yield();

  w_csr_era(era);
  w_csr_prmd(prmd);
}

void 
machine_trap()
{
  panic("machine error");
}

void
clockintr()
{
  acquire(&tickslock);
  ticks++;
  wakeup(&ticks);
  release(&tickslock);
  if (cpuid() == 0) {
    virtio_net_poll();
    net_loopback_poll();
    tcp_timer();
    check_alarms();
  }
}

int
devintr()
{
  uint32 estat = r_csr_estat();
  uint32 ecfg = r_csr_ecfg();

  if(estat & ecfg & HWI_VEC) {
    uint64 irq = hal_irq_claim();
    if(irq & (1UL << UART0_IRQ)){
      uartintr();

      hal_irq_complete(1UL << UART0_IRQ);
    } else if(irq & (1UL << VIRTIO0_IRQ)){
      // With legacy INTx signalling, a completion that arrives while
      // the previous one is being acknowledged can be swallowed by
      // the APIC/EXTIOI chain (the line never drops, so nothing new
      // is raised).  Loop until every posted completion has been
      // processed, otherwise the waiter on the disk buffer would
      // sleep forever.
      do {
        virtio_disk_intr();
        hal_irq_complete(1UL << VIRTIO0_IRQ);
      } while(virtio_disk_pending());
    } else if(irq){
       printf("unexpected interrupt irq=0x%lx\n", irq);
       hal_irq_complete(irq);
    }

    return 1;
  } else if(estat & ecfg & TI_VEC){
    if(cpuid() == 0){
      clockintr();
      // Backstop for lost virtio completion interrupts: the timer
      // does not depend on the external interrupt chain.
      virtio_disk_watchdog();
    }

    w_csr_ticlr(r_csr_ticlr() | CSR_TICLR_CLR);

    return 2;
  } else {
    return 0;
  }
}
