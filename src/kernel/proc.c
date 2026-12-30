#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

// User signal-return trampoline shared by all processes (mapped lazily).
#ifdef ARCH_LOONGARCH
#define SIGTRAMP_VA 0x700000000000ULL
#else
#define SIGTRAMP_VA 0x3f00000000ULL
#endif
static uint64 sigtramp_page;

extern void forkret(void);
static void freeproc(struct proc *p);

#ifndef ARCH_LOONGARCH
extern char trampoline[]; // trampoline.S
#endif

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;
  
  for(p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    char *pa2 = kalloc();
    if(pa == 0 || pa2 == 0)
      panic("kalloc");
    uint64 va = KSTACK((int) (p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
    kvmmap(kpgtbl, va + PGSIZE, (uint64)pa2, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;
  
  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  for(p = proc; p < &proc[NPROC]; p++) {
      initlock(&p->lock, "proc");
      p->state = UNUSED;
      p->kstack = KSTACK((int) (p - proc));
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;
  
  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;
  memset(p->fp, 0, sizeof(p->fp));
  p->fcsr = 0;
#ifdef ARCH_LOONGARCH
  memset(p->vs, 0, sizeof(p->vs));
#endif

  // Allocate a trapframe page.
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + KSTACKSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if(p->trapframe)
    kfree((void*)p->trapframe);
  p->trapframe = 0;
  if(p->pagetable){
    // 解释器映射可能落在 sz 之内或之外，先单独解映射，避免 freewalk
    // 撞到叶子页，也避免与 uvmfree 重复释放。
    if(p->interp_size)
      uvmunmap(p->pagetable, p->interp_base, p->interp_size/PGSIZE, 1);
    proc_freepagetable(p->pagetable, p->sz);
  }
  p->pagetable = 0;
  p->interp_base = 0;
  p->interp_size = 0;
  p->sz = 0;
  p->brk = 0;
  p->sigalrm_handler = 0;
  p->sigalrm_restorer = 0;
  p->sigint_handler = 0;
  p->sigint_restorer = 0;
  p->sigusr1_handler = 0;
  p->sigusr1_restorer = 0;
  p->sigchld_handler = 0;
  p->sigchld_restorer = 0;
  p->sig_pending = 0;
  p->alarm_expiry = 0;
  p->alarm_interval = 0;
  p->sig_active = 0;
  p->sig_saved_valid = 0;
  p->interp_base = 0;
  p->interp_size = 0;
  p->pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
    return 0;

#ifndef ARCH_LOONGARCH
  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }
#endif

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
#ifdef ARCH_LOONGARCH
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_P | PTE_W | PTE_MAT | PTE_D) < 0){
#else
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
#endif
#ifndef ARCH_LOONGARCH
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
#endif
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
#ifndef ARCH_LOONGARCH
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
#endif
  if (walkaddr(pagetable, SIGTRAMP_VA))
    uvmunmap(pagetable, SIGTRAMP_VA, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;
  
  memset(p->fdcloexec, 0, sizeof(p->fdcloexec));
  p->cwd = namei("/");
  safestrcpy(p->cwdpath, "/", MAXPATH);

  p->state = RUNNABLE;

  release(&p->lock);
}

// Shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  if(n > 0){
    if((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if(n < 0){
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
kfork(void)
{
  return kfork_stack(0);
}

int
kfork_stack(uint64 stack)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if((np = allocproc()) == 0){
    return -1;
  }

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;
  np->brk = p->brk;
  np->sigalrm_handler = p->sigalrm_handler;
  np->sigalrm_restorer = p->sigalrm_restorer;
  np->sigint_handler = p->sigint_handler;
  np->sigint_restorer = p->sigint_restorer;
  np->sigusr1_handler = p->sigusr1_handler;
  np->sigusr1_restorer = p->sigusr1_restorer;
  np->sigchld_handler = p->sigchld_handler;
  np->sigchld_restorer = p->sigchld_restorer;
  np->sig_pending = 0;
  np->alarm_expiry = 0;
  np->alarm_interval = 0;
  np->sig_active = 0;
  np->sig_saved_valid = 0;

  // 解释器（ld.so）映射可能在 p->sz 之外，也可能在之内（LoongArch 官方
  // 程序链接在 0x120000000，p->sz 会把 0x30000000 的解释器包进去）。
  // uvmcopy 已经复制了 [0, p->sz) 内的映射，只补拷超出 p->sz 的部分，
  // 否则会对同一批解释器页重复 mappages。
  if(p->interp_size){
    uint64 ib = p->interp_base;
    uint64 ie = p->interp_base + p->interp_size;
    uint64 copied_end = PGROUNDUP(p->sz);
    if(ib < copied_end)
      ib = copied_end;
    if(ib < ie){
      if(uvmcopy_range(p->pagetable, np->pagetable, ib, ie) < 0){
        freeproc(np);
        release(&np->lock);
        return -1;
      }
    }
    np->interp_base = p->interp_base;
    np->interp_size = p->interp_size;
  }

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);
  memmove(np->fp, p->fp, sizeof(np->fp));
  np->fcsr = p->fcsr;
#ifdef ARCH_LOONGARCH
  memmove(np->vs, p->vs, sizeof(np->vs));
#endif

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;
  if(stack)
    np->trapframe->sp = stack;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  memmove(np->fdcloexec, p->fdcloexec, sizeof(p->fdcloexec));
  np->cwd = idup(p->cwd);
  safestrcpy(np->cwdpath, p->cwdpath, MAXPATH);

  safestrcpy(np->name, p->name, sizeof(p->name));
  np->is_linux = p->is_linux;

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&np->lock);
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    if(pp->parent == p){
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
kexit(int status)
{
  struct proc *p = myproc();

  if(p == initproc)
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);

  // Linux SIGCHLD: wake a parent blocked in rt_sigsuspend/select so its
  // wait builtin can reap the exited child.  The compatibility layer only
  // keeps a pending bit; the handler (if any) is invoked on return to user.
  if(p->parent){
    acquire(&p->parent->lock);
    p->parent->sig_pending |= 4;
    if(p->parent->state == SLEEPING)
      p->parent->state = RUNNABLE;
    release(&p->parent->lock);
  }
  
  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
kwait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent == p){
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if(pp->state == ZOMBIE){
          // Found one.
          pid = pp->pid;
          if(addr != 0 && copyout(p->pagetable, addr, (char *)&pp->xstate,
                                  sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if(!havekids || killed(p)){
      release(&wait_lock);
      return -1;
    }
    
    // Wait for a child to exit.
    sleep(p, &wait_lock);  //DOC: wait-sleep
  }
}

// Wait for a child matching pid.  WNOHANG (1) returns 0 when matching
// children exist but none has exited.  -1 means no matching child.
int
kwait4(int pid, uint64 addr, int options)
{
  struct proc *pp;
  int havekids, retpid;
  struct proc *p = myproc();

  acquire(&wait_lock);
  for(;;){
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent != p)
        continue;
      if(pid > 0 && pp->pid != pid)
        continue;
      acquire(&pp->lock);
      havekids = 1;
      if(pp->state == ZOMBIE){
        retpid = pp->pid;
        if(addr != 0 && copyout(p->pagetable, addr, (char *)&pp->xstate,
                                sizeof(pp->xstate)) < 0){
          release(&pp->lock);
          release(&wait_lock);
          return -1;
        }
        freeproc(pp);
        release(&pp->lock);
        release(&wait_lock);
        return retpid;
      }
      release(&pp->lock);
    }
    if(!havekids || killed(p)){
      release(&wait_lock);
      return -1;
    }
    if(options & 1){
      release(&wait_lock);
      return 0;
    }
    sleep(p, &wait_lock);
  }
}

// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;
  for(;;){
    // The most recent process to run may have had interrupts
    // turned off; enable them to avoid a deadlock if all
    // processes are waiting. Then turn them back off
    // to avoid a possible race between an interrupt
    // and wfi.
    intr_on();
    intr_off();

    int found = 0;
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
        found = 1;
      }
      release(&p->lock);
    }
    if(found == 0) {
      // nothing to run; stop running on this core until an interrupt.
      cpu_idle();
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&p->lock))
    panic("sched p->lock");
  if(mycpu()->noff != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched RUNNING");
  if(intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
#ifndef ARCH_LOONGARCH
  extern char userret[];
#else
  extern void usertrapret(void);
#endif
  static int first = 1;
  struct proc *p = myproc();

  // Still holding p->lock from scheduler.
  release(&p->lock);

  if (first) {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    fsinit(ROOTDEV);

    first = 0;
    // ensure other cores see first=0.
    __sync_synchronize();

    // We can invoke kexec() now that file system is initialized.
    // Put the return value (argc) of kexec into a0.
    p->trapframe->a0 = kexec("/init", (char *[]){ "/init", 0 });
    if (p->trapframe->a0 == -1) {
      panic("exec");
    }
  }

  // return to user space, mimicing usertrap()'s return.
#ifdef ARCH_LOONGARCH
  usertrapret();
#else
  prepare_return();
  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
#endif
}

// Sleep on channel chan, releasing condition lock lk.
// Re-acquires lk when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.

  acquire(&p->lock);  //DOC: sleeplock1
  release(lk);

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  release(&p->lock);
  acquire(lk);
}

// Wake up all processes sleeping on channel chan.
// Caller should hold the condition lock.
void
wakeup(void *chan)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    if(p != myproc()){
      acquire(&p->lock);
      if(p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
      }
      release(&p->lock);
    }
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kkill(int pid)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      p->killed = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        p->state = RUNNABLE;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

// Linux kill(pid, sig): sig 0 is an existence probe.  SIGUSR1 is queued for
// delivery through the handler trampoline; other signals retain the old
// "kill the process" behaviour.  This is what lmbench's lat_sig needs.
int
ksignal(int pid, int sig)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      if(sig == 0){
        release(&p->lock);
        return 0;
      }
      if(sig == 10){
        p->sig_pending |= 2;
        if(p->state == SLEEPING)
          p->state = RUNNABLE;
        release(&p->lock);
        return 0;
      }
      if(sig == 17){
        p->sig_pending |= 4;
        if(p->state == SLEEPING)
          p->state = RUNNABLE;
        release(&p->lock);
        return 0;
      }
      p->killed = 1;
      if(p->state == SLEEPING)
        p->state = RUNNABLE;
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;
  
  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [USED]      "used",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}

// Deliver a pending SIGALRM to the user handler.  We keep the interrupted
// register context in the proc and map a tiny user trampoline that invokes
// rt_sigreturn, so the handler's ordinary return reaches the saved context.
void
sigdeliver(struct proc *p)
{
  uint64 handler;

  int signo;

  if (p->sig_pending == 0 || p->sig_active)
    return;
  if (p->sig_pending & 1) {
    signo = 14;
    handler = p->sigalrm_handler;
    p->sig_pending &= ~1ULL;
  } else if (p->sig_pending & 2) {
    signo = 10;
    handler = p->sigusr1_handler;
    p->sig_pending &= ~2ULL;
  } else if (p->sig_pending & 4) {
    signo = 17;
    handler = p->sigchld_handler;
    p->sig_pending &= ~4ULL;
  } else
    return;
  if (handler <= 1)
    return;
  if (walkaddr(p->pagetable, SIGTRAMP_VA) == 0) {
    uchar *pg;
    if (sigtramp_page == 0) {
      pg = kalloc();
      if (pg == 0)
        return;
      memset(pg, 0, PGSIZE);
#ifdef ARCH_LOONGARCH
      ((uint *)pg)[0] = 0x03822c0b; // li.w a7, SYS_rt_sigreturn
      ((uint *)pg)[1] = 0x002b0000; // syscall 0
#else
      ((uint *)pg)[0] = 0x08b00893; // li a7, SYS_rt_sigreturn
      ((uint *)pg)[1] = 0x00000073; // ecall
      asm volatile("fence.i" ::: "memory");
#endif
      sigtramp_page = (uint64)pg;
    }
#ifdef ARCH_LOONGARCH
    if (mappages(p->pagetable, SIGTRAMP_VA, PGSIZE, sigtramp_page,
                 PTE_P | PTE_PLV | PTE_MAT) != 0)
      return;
    tlbinit();
#else
    if (mappages(p->pagetable, SIGTRAMP_VA, PGSIZE, sigtramp_page,
                 PTE_R | PTE_X | PTE_U) != 0)
      return;
    sfence_vma();
#endif
  }
  p->sig_saved = *(p->trapframe);
  p->sig_saved_valid = 1;
  p->sig_active = 1;
#ifdef ARCH_LOONGARCH
  p->trapframe->era = handler;
#else
  p->trapframe->epc = handler;
#endif
  p->trapframe->ra = SIGTRAMP_VA;
  p->trapframe->a0 = signo;
}

// Called from the 10 Hz clock interrupt.  An expired alarm raises SIGALRM and
// wakes a process blocked in a socket/select syscall so it can return -EINTR.
void
check_alarms(void)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->alarm_expiry &&
        ticks >= p->alarm_expiry) {
      p->sig_pending |= 1;
      if (p->alarm_interval)
        p->alarm_expiry = ticks + p->alarm_interval;
      else
        p->alarm_expiry = 0;
      if (p->state == SLEEPING)
        p->state = RUNNABLE;
    }
    release(&p->lock);
  }
}

int
sigpending(void)
{
  struct proc *p = myproc();

  if (p == 0 || p->sig_pending == 0)
    return 0;
  // 只有安装了用户处理函数（handler > 1）的信号才应打断阻塞 I/O。
  // SIGCHLD 默认忽略，若只留下 pending 位就让 read/connect 返回 -EINTR，
  // 父进程会把子进程退出误判成网络错误/没有 EOF。
  if ((p->sig_pending & 1) && p->sigalrm_handler > 1)
    return 1;
  if ((p->sig_pending & 2) && p->sigusr1_handler > 1)
    return 1;
  if ((p->sig_pending & 4) && p->sigchld_handler > 1)
    return 1;
  return 0;
}
