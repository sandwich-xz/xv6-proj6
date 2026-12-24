#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "net.h"


#ifndef ARCH_LOONGARCH
// RISC-V: 用户态使用 FPU（SSTATUS_FS 已打开）。内核自己不用浮点，但 SMP 下
// 每个 hart 只有一个 FP 寄存器组；进程被抢占/切换后，别的进程的 FPU 计算
// 会覆盖现场。必须在每次从用户态进内核时保存，返回用户态前恢复。
static void
fpsave(struct proc *p)
{
  uint64 cs;
  asm volatile("frcsr %0" : "=r"(cs));
  p->fcsr = cs;
  asm volatile(
    "fsd f0,   0(%0)\n"
    "fsd f1,   8(%0)\n"
    "fsd f2,  16(%0)\n"
    "fsd f3,  24(%0)\n"
    "fsd f4,  32(%0)\n"
    "fsd f5,  40(%0)\n"
    "fsd f6,  48(%0)\n"
    "fsd f7,  56(%0)\n"
    "fsd f8,  64(%0)\n"
    "fsd f9,  72(%0)\n"
    "fsd f10, 80(%0)\n"
    "fsd f11, 88(%0)\n"
    "fsd f12, 96(%0)\n"
    "fsd f13, 104(%0)\n"
    "fsd f14, 112(%0)\n"
    "fsd f15, 120(%0)\n"
    "fsd f16, 128(%0)\n"
    "fsd f17, 136(%0)\n"
    "fsd f18, 144(%0)\n"
    "fsd f19, 152(%0)\n"
    "fsd f20, 160(%0)\n"
    "fsd f21, 168(%0)\n"
    "fsd f22, 176(%0)\n"
    "fsd f23, 184(%0)\n"
    "fsd f24, 192(%0)\n"
    "fsd f25, 200(%0)\n"
    "fsd f26, 208(%0)\n"
    "fsd f27, 216(%0)\n"
    "fsd f28, 224(%0)\n"
    "fsd f29, 232(%0)\n"
    "fsd f30, 240(%0)\n"
    "fsd f31, 248(%0)\n"
    : : "r"(p->fp) : "memory");
}

static void
fprestore(struct proc *p)
{
  asm volatile(
    "fld f0,   0(%0)\n"
    "fld f1,   8(%0)\n"
    "fld f2,  16(%0)\n"
    "fld f3,  24(%0)\n"
    "fld f4,  32(%0)\n"
    "fld f5,  40(%0)\n"
    "fld f6,  48(%0)\n"
    "fld f7,  56(%0)\n"
    "fld f8,  64(%0)\n"
    "fld f9,  72(%0)\n"
    "fld f10, 80(%0)\n"
    "fld f11, 88(%0)\n"
    "fld f12, 96(%0)\n"
    "fld f13, 104(%0)\n"
    "fld f14, 112(%0)\n"
    "fld f15, 120(%0)\n"
    "fld f16, 128(%0)\n"
    "fld f17, 136(%0)\n"
    "fld f18, 144(%0)\n"
    "fld f19, 152(%0)\n"
    "fld f20, 160(%0)\n"
    "fld f21, 168(%0)\n"
    "fld f22, 176(%0)\n"
    "fld f23, 184(%0)\n"
    "fld f24, 192(%0)\n"
    "fld f25, 200(%0)\n"
    "fld f26, 208(%0)\n"
    "fld f27, 216(%0)\n"
    "fld f28, 224(%0)\n"
    "fld f29, 232(%0)\n"
    "fld f30, 240(%0)\n"
    "fld f31, 248(%0)\n"
    : : "r"(p->fp) : "memory");
  asm volatile("csrw fcsr, %0" : : "r"(p->fcsr));
}
#else
static void fpsave(struct proc *p) { (void)p; }
static void fprestore(struct proc *p) { (void)p; }
#endif

struct spinlock tickslock;
uint ticks;

extern char trampoline[], uservec[];

// in kernelvec.S, calls kerneltrap().
void kernelvec();

extern int devintr();

void
trapinit(void)
{
  initlock(&tickslock, "time");
}

// set up to take exceptions and traps while in the kernel.
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

//
// handle an interrupt, exception, or system call from user space.
// called from, and returns to, trampoline.S
// return value is user satp for trampoline.S to switch to.
//
uint64
usertrap(void)
{
  int which_dev = 0;

  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);  //DOC: kernelvec

  struct proc *p = myproc();

  fpsave(p);

  // save user program counter.
  p->trapframe->epc = r_sepc();
  
  if(r_scause() == 8){
    // system call

    if(killed(p))
      kexit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    p->trapframe->epc += 4;

    // an interrupt will change sepc, scause, and sstatus,
    // so enable only now that we're done with those registers.
    intr_on();

    syscall();
  } else if((which_dev = devintr()) != 0){
    // ok
  } else if((r_scause() == 15 || r_scause() == 13 || r_scause() == 12) &&
            vmfault(p->pagetable, r_stval(), (r_scause() == 13)? 1 : 0) != 0) {
    // page fault on lazily-allocated page
  } else {
    printf("usertrap(): unexpected scause 0x%lx pid=%d\n", r_scause(), p->pid);
    printf("            sepc=0x%lx stval=0x%lx sp=0x%lx a0=0x%lx sz=0x%lx\n", r_sepc(), r_stval(), p->trapframe->sp, p->trapframe->a0, p->sz);
    setkilled(p);
  }

  if(killed(p))
    kexit(-1);

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2)
    yield();

  sigdeliver(p);

  prepare_return();

  // the user page table to switch to, for trampoline.S
  uint64 satp = MAKE_SATP(p->pagetable);

  // return to trampoline.S; satp value in a0.
  return satp;
}

//
// set up trapframe and control registers for a return to user space
//
void
prepare_return(void)
{
  struct proc *p = myproc();

  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(). because a trap from kernel
  // code to usertrap would be a disaster, turn off interrupts.
  intr_off();

  // send syscalls, interrupts, and exceptions to uservec in trampoline.S
  uint64 trampoline_uservec = TRAMPOLINE + (uservec - trampoline);
  w_stvec(trampoline_uservec);

  // set up trapframe values that uservec will need when
  // the process next traps into the kernel.
  p->trapframe->kernel_satp = r_satp();         // kernel page table
  p->trapframe->kernel_sp = p->kstack + KSTACKSIZE; // process's kernel stack
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp();         // hartid for cpuid()

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
  
  // set S Previous Privilege mode to User.
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode
  x |= SSTATUS_SPIE; // enable interrupts in user mode
  x |= SSTATUS_FS; // 允许用户态使用浮点指令（musl/glibc 的 setjmp 会保存 fp 寄存器）
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  w_sepc(p->trapframe->epc);

  fprestore(p);
}

// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  uint64 sepc = r_sepc();
  uint64 sstatus = r_sstatus();
  uint64 scause = r_scause();
  
  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  if((which_dev = devintr()) == 0){
    // interrupt or trap from an unknown source
    printf("scause=0x%lx sepc=0x%lx stval=0x%lx\n", scause, r_sepc(), r_stval());
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2 && myproc() != 0)
    yield();

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}

void
clockintr()
{
  // Only the boot hart advances the global wall-clock tick.  All harts still
  // receive timer interrupts for preemption, but counting every hart would
  // make ticks run NCPU times too fast under -smp.
  if(cpuid() == boot_hart){
    acquire(&tickslock);
    ticks++;
    wakeup(&ticks);
    release(&tickslock);
    net_loopback_poll();
    tcp_timer();
    check_alarms();
  }

  // ask for the next timer interrupt. this also clears
  // the interrupt request. 1000000 is about a tenth
  // of a second.
  sbi_set_timer(r_time() + 1000000);
}

// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  if(scause == 0x8000000000000009L){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    int irq = hal_irq_claim();

    if(irq == UART0_IRQ){
      uartintr();
    } else if(irq >= 1 && irq <= 8){
      // Virtio-mmio slot n raises IRQ n+1.  Scan-based drivers handle all
      // their devices, so no fixed slot assignment is needed.
      virtio_disk_intr();
      virtio_net_intr();
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    if(irq)
      hal_irq_complete(irq);

    return 1;
  } else if(scause == 0x8000000000000005L){
    // timer interrupt.
    clockintr();
    return 2;
  } else {
    return 0;
  }
}
