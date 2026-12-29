#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

volatile static int started = 0;

// start() jumps here in supervisor mode on all CPUs.
void
main()
{
  if(cpuid() == boot_hart){
    consoleinit();
    printfinit();
    printf("\n");
    printf("xv6 kernel is booting\n");
    printf("\n");
    kinit();         // physical page allocator
    kvminit();       // create kernel page table
    kvminithart();   // turn on paging
    procinit();      // process table
    trapinit();      // trap vectors
    trapinithart();  // install kernel trap vector
    hal_intr_init(); // set up interrupt controller
    hal_intr_inithart();
    binit();         // buffer cache
    iinit();         // inode table
    fileinit();      // file table
    vfsinit();       // virtual file system
    hal_disk_init(); // emulated hard disk
    virtio_net_init();
    netinit();       // network device (proj6)
    rng_init();      // kernel CSPRNG for urandom/getrandom/ISS
    userinit();      // first user process
#ifdef ARCH_RISCV
    start_secondary_harts();
#endif
    __sync_synchronize();
    started = 1;
  } else {
    while(started == 0)
      ;
    __sync_synchronize();
    printf("hart %d starting\n", cpuid());
    kvminithart();    // turn on paging
    trapinithart();   // install kernel trap vector
    hal_intr_inithart();
  }

  scheduler();        
}
