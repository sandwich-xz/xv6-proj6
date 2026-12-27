// Saved registers for kernel context switches.
struct context {
  uint64 ra;
  uint64 sp;

  // callee-saved
  uint64 s0;
  uint64 s1;
  uint64 s2;
  uint64 s3;
  uint64 s4;
  uint64 s5;
  uint64 s6;
  uint64 s7;
  uint64 s8;
#ifndef ARCH_LOONGARCH
  uint64 s9;
  uint64 s10;
  uint64 s11;
#else
  uint64 fp;
#endif
};

// Per-CPU state.
struct cpu {
  struct proc *proc;          // The process running on this cpu, or null.
  struct context context;     // swtch() here to enter scheduler().
  int noff;                   // Depth of push_off() nesting.
  int intena;                 // Were interrupts enabled before push_off()?
};

extern struct cpu cpus[NCPU];

// per-process data for the trap handling code in trampoline.S.
// sits in a page by itself just under the trampoline page in the
// user page table. not specially mapped in the kernel page table.
// uservec in trampoline.S saves user registers in the trapframe,
// then initializes registers from the trapframe's
// kernel_sp, kernel_hartid, kernel_satp, and jumps to kernel_trap.
// usertrapret() and userret in trampoline.S set up
// the trapframe's kernel_*, restore user registers from the
// trapframe, switch to the user page table, and enter user space.
// the trapframe includes callee-saved user registers like s0-s11 because the
// return-to-user path via usertrapret() doesn't return through
// the entire kernel call stack.
#ifdef ARCH_LOONGARCH
struct trapframe {
  /*   0 */ uint64 ra;
  /*   8 */ uint64 tp;
  /*  16 */ uint64 sp;
  /*  24 */ uint64 a0;
  /*  32 */ uint64 a1;
  /*  40 */ uint64 a2;
  /*  48 */ uint64 a3;
  /*  56 */ uint64 a4;
  /*  64 */ uint64 a5;
  /*  72 */ uint64 a6;
  /*  80 */ uint64 a7;
  /*  88 */ uint64 t0;
  /*  96 */ uint64 t1;
  /* 104 */ uint64 t2;
  /* 112 */ uint64 t3;
  /* 120 */ uint64 t4;
  /* 128 */ uint64 t5;
  /* 136 */ uint64 t6;
  /* 144 */ uint64 t7;
  /* 152 */ uint64 t8;
  /* 160 */ uint64 r21;
  /* 168 */ uint64 fp;
  /* 176 */ uint64 s0;
  /* 184 */ uint64 s1;
  /* 192 */ uint64 s2;
  /* 200 */ uint64 s3;
  /* 208 */ uint64 s4;
  /* 216 */ uint64 s5;
  /* 224 */ uint64 s6;
  /* 232 */ uint64 s7;
  /* 240 */ uint64 s8;
  /* 248 */ uint64 kernel_sp;
  /* 256 */ uint64 kernel_trap;
  /* 264 */ uint64 era;
  /* 272 */ uint64 kernel_hartid;
  /* 280 */ uint64 kernel_pgdl;
};
#else
struct trapframe {
  /*   0 */ uint64 kernel_satp;   // kernel page table
  /*   8 */ uint64 kernel_sp;     // top of process's kernel stack
  /*  16 */ uint64 kernel_trap;   // usertrap()
  /*  24 */ uint64 epc;           // saved user program counter
  /*  32 */ uint64 kernel_hartid; // saved kernel tp
  /*  40 */ uint64 ra;
  /*  48 */ uint64 sp;
  /*  56 */ uint64 gp;
  /*  64 */ uint64 tp;
  /*  72 */ uint64 t0;
  /*  80 */ uint64 t1;
  /*  88 */ uint64 t2;
  /*  96 */ uint64 s0;
  /* 104 */ uint64 s1;
  /* 112 */ uint64 a0;
  /* 120 */ uint64 a1;
  /* 128 */ uint64 a2;
  /* 136 */ uint64 a3;
  /* 144 */ uint64 a4;
  /* 152 */ uint64 a5;
  /* 160 */ uint64 a6;
  /* 168 */ uint64 a7;
  /* 176 */ uint64 s2;
  /* 184 */ uint64 s3;
  /* 192 */ uint64 s4;
  /* 200 */ uint64 s5;
  /* 208 */ uint64 s6;
  /* 216 */ uint64 s7;
  /* 224 */ uint64 s8;
  /* 232 */ uint64 s9;
  /* 240 */ uint64 s10;
  /* 248 */ uint64 s11;
  /* 256 */ uint64 t3;
  /* 264 */ uint64 t4;
  /* 272 */ uint64 t5;
  /* 280 */ uint64 t6;
};
#endif

enum procstate { UNUSED, USED, SLEEPING, RUNNABLE, RUNNING, ZOMBIE };

// Per-process state
struct proc {
  struct spinlock lock;

  // p->lock must be held when using these:
  enum procstate state;        // Process state
  void *chan;                  // If non-zero, sleeping on chan
  int killed;                  // If non-zero, have been killed
  int xstate;                  // Exit status to be returned to parent's wait
  int pid;                     // Process ID

  // wait_lock must be held when using this:
  struct proc *parent;         // Parent process

  // these are private to the process, so p->lock need not be held.
  uint64 kstack;               // Virtual address of kernel stack
  uint64 sz;                   // Size of process memory (bytes)
  uint64 brk;                  // Linux brk() break, independent of mmap bumps
  uint64 interp_base;          // 动态链接器映射区（0 表示没有）
  uint64 interp_size;
  pagetable_t pagetable;       // User page table
  struct trapframe *trapframe; // data page for trampoline.S
  struct context context;      // swtch() here to run process
  struct file *ofile[NOFILE];  // Open files
  char fdcloexec[NOFILE];      // 每个 fd 的 close-on-exec 位
  char execargv[MAXARG][MAXPATH]; // execve 参数暂存（每进程一份，避免并发覆盖）
  struct inode *cwd;           // Current directory
  char cwdpath[MAXPATH];       // cwd 的文本路径（Linux getcwd 用）
  char name[16];               // Process name (debugging)
  int is_linux;                 // 是否按 Linux ABI 分发系统调用
  // minimal Linux SIGALRM/timer support (netperf's alarm() handlers)
  uint64 sigalrm_handler;
  uint64 sigalrm_restorer;
  uint64 sigint_handler;
  uint64 sigint_restorer;
  uint64 sigusr1_handler;
  uint64 sigusr1_restorer;
  uint64 sigchld_handler;
  uint64 sigchld_restorer;
  uint64 sig_pending;           // bit 0: SIGALRM, bit 1: SIGUSR1, bit 2: SIGCHLD
  uint64 alarm_expiry;          // absolute tick; 0 = disabled
  uint64 alarm_interval;        // ticks; 0 = one-shot
  struct trapframe sig_saved;
  int sig_active;
  int sig_saved_valid;
  // 用户浮点寄存器状态：SMP/抢占式切换时必须随进程保存与恢复，
  // 否则别的进程用 FPU 会覆盖当前进程的 f0-f31/fcsr（iperf3 等
  // 用 double 的程序会因此产生随机错误甚至死循环）。
  uint64 fp[32];
  uint64 fcsr;
#ifdef ARCH_LOONGARCH
  uint64 vs[32][2];   // LoongArch LSX v0-v31 (128-bit)
#endif
};
