#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "proc.h"
#include "defs.h"
#include "elf.h"

static int loadseg(pde_t *, uint64, struct inode *, uint, uint);

// map ELF permissions to PTE permission bits.
int flags2perm(int flags)
{
    int perm = 0;
    if(flags & 0x1)
      perm = PTE_X;
    if(flags & 0x2)
      perm |= PTE_W;
    return perm;
}

//
// the implementation of the exec() system call
//
int
kexec(char *path, char **argv)
{
  char *s, *last;
  int i, off;
  uint64 argc, sz = 0, sp, ustack[MAXARG], stackbase;
  struct elfhdr elf;
  struct inode *ip;
  struct proghdr ph;
  pagetable_t pagetable = 0, oldpagetable;
  struct proc *p = myproc();
  char interp[MAXPATH];
  int hasinterp = 0;
  int xv6interp = 0;
  uint64 interp_entry = 0, interp_base = 0, interp_size = 0;
  uint64 sz1;

  begin_op();

  // Open the executable file.
  ip = namei(path);
  if(ip == 0 && path[0] != '/'){
    // Bare command names (no '/') fall back to the root directory,
    // so programs installed in "/" work from any working directory.
    int i, slash;
    char rootpath[MAXPATH];

    slash = 0;
    for(i = 0; path[i]; i++)
      if(path[i] == '/')
        slash = 1;
    if(!slash && strlen(path) + 2 <= sizeof(rootpath)){
      rootpath[0] = '/';
      safestrcpy(rootpath + 1, path, sizeof(rootpath) - 1);
      ip = namei(rootpath);
    }
  }
  if(ip == 0){
    end_op();
    // Linux execve(2) must report ENOENT.  Busybox on LoongArch probes
    // /usr/local/bin before /bin; returning EPERM made its PATH search stop at
    // the first missing candidate instead of reaching /bin/<name>.
    // Keep the historic -1 for native xv6 exec callers.
    return p->is_linux ? -2 : -1;
  }
  ilock(ip);

  // Read the ELF header.  Text scripts without #! can be shorter than an ELF
  // header (the libctest helper scripts are not the only examples), so do not
  // reject a short non-ELF file before the script path below sees it.
  memset(&elf, 0, sizeof(elf));
  int hdr_n = vfs_readi(ip, 0, (uint64)&elf, 0, sizeof(elf));
  if(hdr_n <= 0 || (hdr_n < sizeof(elf) && elf.magic == ELF_MAGIC))
    goto bad;

  // 不是 ELF：若是 "#!解释器" 脚本，按 Linux 语义转交解释器。
  if(elf.magic != ELF_MAGIC){
    char line[MAXPATH];
    int n = vfs_readi(ip, 0, (uint64)line, 0, sizeof(line) - 1);
    int isshebang = (n > 2 && line[0] == '#' && line[1] == '!');

    // Linux execve normally returns ENOEXEC for text without #! and lets the
    // shell interpret it.  Our ash did not take that fallback (it reported
    // EPERM), so for Linux-ABI processes route such files straight through
    // busybox's shell.  This also covers helper scripts shorter than an ELF
    // header.  Native xv6 programs keep the old failure behaviour.
    if(isshebang || myproc()->is_linux){
      char script[MAXPATH], sarg[MAXPATH];
      char *nargv[MAXARG];
      int m, k = 0, argi = 0;

      if(isshebang){
        char *q = line + 2, *sp;

        while(*q == ' ' || *q == '\t')
          q++;
        sp = q;
        while(*sp && *sp != ' ' && *sp != '\t' && *sp != '\n' && *sp != '\r')
          sp++;
        m = (int)(sp - q);
        if(m <= 0 || m > MAXPATH - 1)
          goto bad;
        memmove(script, q, m);
        script[m] = 0;

        sarg[0] = 0;
        while(*sp == ' ' || *sp == '\t')
          sp++;
        if(*sp && *sp != '\n' && *sp != '\r'){
          char *a = sp;
          while(*sp && *sp != ' ' && *sp != '\t' && *sp != '\n' && *sp != '\r')
            sp++;
          m = (int)(sp - a);
          if(m > MAXPATH - 1)
            m = MAXPATH - 1;
          memmove(sarg, a, m);
          sarg[m] = 0;
        }
      } else {
        safestrcpy(script, "/bin/sh", MAXPATH);
        sarg[0] = 0;
      }

      iunlockput(ip);
      end_op();

      // Linux scripts say "#!/bin/sh" (or similar).  This kernel keeps the
      // busybox at /mnt/busybox on the root disk or next to the official test
      // scripts under /mnt/musl and /mnt/glibc.
      {
        char base[32];
        char *b = script + strlen(script) - 1;
        int k, isbb, found = 0;
        char cand[MAXPATH];
        const char *dirs[9];
        int nd = 0;

        while(b > script && *b != '/')
          b--;
        if(*b == '/')
          b++;
        for(k = 0; b[k] && k < (int)sizeof(base) - 1; k++)
          base[k] = b[k];
        base[k] = 0;
        isbb = (strncmp(base, "busybox", 32) == 0 || strncmp(base, "sh", 32) == 0 ||
                strncmp(base, "ash", 32) == 0 || strncmp(base, "bash", 32) == 0);
        if(isbb){
          if(strncmp(path, "/mnt/glibc/", 11) == 0)
            dirs[nd++] = "/mnt/glibc/";
          if(strncmp(path, "/mnt/musl/", 10) == 0)
            dirs[nd++] = "/mnt/musl/";
          dirs[nd++] = "/mnt/";
          dirs[nd++] = "/mnt/musl/";
          dirs[nd++] = "/mnt/glibc/";
          dirs[nd++] = "/";
          dirs[nd++] = "/bin/";
          for(int d = 0; d < nd && !found; d++){
            int n = 0;
            for(const char *q = dirs[d]; *q && n < MAXPATH - 8; q++)
              cand[n++] = *q;
            for(const char *q = "busybox"; *q && n < MAXPATH - 1; q++)
              cand[n++] = *q;
            cand[n] = 0;
            struct inode *ti = namei(cand);
            if(ti){
              iput(ti);
              safestrcpy(script, cand, MAXPATH);
              found = 1;
            }
          }
          if(!found)
            safestrcpy(script, "/mnt/busybox", MAXPATH);
          nargv[argi++] = base;
        } else {
          nargv[argi++] = script;
        }
      }
      if(sarg[0])
        nargv[argi++] = sarg;
      nargv[argi++] = path;
      for(k = 1; argv[k] && argi < MAXARG - 1; k++)
        nargv[argi++] = argv[k];
      nargv[argi] = 0;
      return kexec(script, nargv);
    }
    goto bad;
  }

  if((pagetable = proc_pagetable(p)) == 0)
    goto bad;

  // Load program into memory.
  uint64 first_load_va = 0, first_load_off = 0;
  // PIE 主程序（ET_DYN, p_vaddr 从 0 起）给一个装载基址，和 Linux 一致；
  // 直接映射到 0 会让 ld.so 在低位地址上算错。
  uint64 main_shift = 0;
  int seen_load = 0;
  uint64 load_min = ~0ULL, load_max = 0;  // page-aligned loadable range
  if(elf.type == 3)
    main_shift = 0x10000;

  // First pass: read PT_INTERP and find the page range actually covered by
  // PT_LOAD.  LoongArch Linux ELF images are linked near 0x120000000;
  // mapping the huge hole below that address would exhaust physical memory.
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){
    if(vfs_readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      goto bad;
    if(ph.type == ELF_PROG_INTERP){
      if(ph.filesz >= sizeof(interp))
        goto bad;
      if(vfs_readi(ip, 0, (uint64)interp, ph.off, (uint)ph.filesz) != ph.filesz)
        goto bad;
      interp[ph.filesz] = 0;
      hasinterp = 1;
      xv6interp = (interp[0] == '/' && interp[1] == 'l' && interp[2] == 'd' &&
                   interp[3] == '.' && interp[4] == 's' && interp[5] == 'o' &&
                   interp[6] == 0);
      continue;
    }
    if(ph.type != ELF_PROG_LOAD)
      continue;
    if(ph.memsz < ph.filesz)
      goto bad;
    if(ph.vaddr + ph.memsz < ph.vaddr ||
       ph.vaddr + ph.memsz + main_shift < ph.vaddr)
      goto bad;
    if(!seen_load){
      seen_load = 1;
      first_load_va = ph.vaddr + main_shift;
      first_load_off = ph.off;
    }
    {
      uint64 start = PGROUNDDOWN(ph.vaddr + main_shift);
      uint64 end = PGROUNDUP(ph.vaddr + main_shift + ph.memsz);
      if(start < load_min)
        load_min = start;
      if(end > load_max)
        load_max = end;
    }
  }
  if(!seen_load)
    goto bad;

  // Map the union range once.  The loader that follows writes only the file
  // backed bytes; pages and BSS gaps are zero from uvmalloc.
  if((sz1 = uvmalloc(pagetable, load_min, load_max, PTE_X)) == 0)
    goto bad;
  sz = load_max;

  // Second pass: actually copy the segment contents.
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){
    if(vfs_readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      goto bad;
    if(ph.type != ELF_PROG_LOAD)
      continue;
    iunlock(ip);
    if(loadseg(pagetable, ph.vaddr + main_shift, ip, ph.off, ph.filesz) < 0){
      ilock(ip);
      goto bad;
    }
    ilock(ip);
  }

  // Third pass: restore each segment's exact permissions.  The union mapping
  // above starts as non-writable so the gap below a high load address is never
  // mapped, but text must remain read-only for copyout() to reject it.
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){
    if(vfs_readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      goto bad;
    if(ph.type != ELF_PROG_LOAD)
      continue;
    uint64 start = PGROUNDDOWN(ph.vaddr + main_shift);
    uint64 end = PGROUNDUP(ph.vaddr + main_shift + ph.memsz);
    for(uint64 a = start; a < end; a += PGSIZE){
      pte_t *pte = walk(pagetable, a, 0);
      if(pte == 0)
        continue;
#ifdef ARCH_RISCV
      *pte = (*pte & ~(PTE_R|PTE_W|PTE_X|PTE_U)) |
             PTE_R | PTE_U | flags2perm(ph.flags);
#else
      *pte &= ~(PTE_W | PTE_D);
      if(ph.flags & 0x2)
        *pte |= PTE_W | PTE_D;
#endif
    }
  }
  iunlockput(ip);
  end_op();
  ip = 0;

  // 如果可执行文件带 PT_INTERP，把解释器（ld.so）映射到它自己的固定地址。
  // 解释器单独占一段地址，不并入 sz，否则会把 0x30000000 以下的空洞全部
  // 按页映射出来。
  if(hasinterp){
    struct elfhdr ielf;
    struct proghdr iph;
    struct inode *iip;
    uint64 imin = ~0ULL, imax = 0;
    uint64 interp_shift = 0;
    int k;

    iip = namei(interp);
    if(iip == 0){
      // 官方测试盘把 glibc 放在 /glibc/lib，而去动态程序的 PT_INTERP 是
      // /lib/ld-linux-riscv64-lp64d.so.1，这里做一次路径回退映射。
      char alt[MAXPATH];
      const char *base = interp;
      const char *q;

      for(q = interp; *q; q++)
        if(*q == '/')
          base = q + 1;
      safestrcpy(alt, "/mnt/glibc/lib/", MAXPATH);
      safestrcpy(alt + 15, base, MAXPATH - 15);
      iip = namei(alt);
      if(iip == 0){
        safestrcpy(alt, "/mnt/musl/lib/", MAXPATH);
        safestrcpy(alt + 14, base, MAXPATH - 14);
        iip = namei(alt);
      }
      if(iip == 0 && strncmp(base, "ld-musl", 7) == 0){
        // musl's libc.so is also its dynamic linker; the official disk has
        // no separate ld-musl symlink.
        iip = namei("/mnt/musl/lib/libc.so");
      }
    }
    if(iip == 0)
      goto bad;
    ilock(iip);
    if(vfs_readi(iip, 0, (uint64)&ielf, 0, sizeof(ielf)) != sizeof(ielf) ||
       ielf.magic != ELF_MAGIC){
      iunlockput(iip);
      goto bad;
    }
    for(k = 0; k < ielf.phnum; k++){
      if(vfs_readi(iip, 0, (uint64)&iph, ielf.phoff + k*sizeof(iph), sizeof(iph)) != sizeof(iph)){
        iunlockput(iip);
        goto bad;
      }
      if(iph.type != ELF_PROG_LOAD)
        continue;
      if(iph.vaddr < imin)
        imin = iph.vaddr;
      if(iph.vaddr + iph.memsz > imax)
        imax = iph.vaddr + iph.memsz;
    }
    if(imax == 0){
      iunlockput(iip);
      goto bad;
    }
    // 解释器多半是 ET_DYN（p_vaddr 从 0 开始），直接按 vaddr 映射会和
    // 主程序（同样是 PIE）在 0 附近互相覆盖。这里给它挑一个固定的高基址。
    interp_base = imin & ~(PGSIZE - 1);
    if(ielf.type == 3 || interp_base == 0)
      interp_base = 0x30000000;
    interp_size = PGROUNDUP(imax) - (imin & ~(PGSIZE - 1));
    if(uvmalloc(pagetable, interp_base, interp_base + interp_size, PTE_W | PTE_X) == 0){
      iunlockput(iip);
      goto bad;
    }
    interp_shift = interp_base - (imin & ~(PGSIZE - 1));
    for(k = 0; k < ielf.phnum; k++){
      if(vfs_readi(iip, 0, (uint64)&iph, ielf.phoff + k*sizeof(iph), sizeof(iph)) != sizeof(iph)){
        iunlockput(iip);
        goto bad;
      }
      if(iph.type != ELF_PROG_LOAD)
        continue;
      iunlock(iip);
      if(loadseg(pagetable, iph.vaddr + interp_shift, iip, iph.off, iph.filesz) < 0){
        ilock(iip);
        iunlockput(iip);
        goto bad;
      }
      ilock(iip);
    }
    interp_entry = ielf.entry + interp_shift;
    iunlockput(iip);
  }

  p = myproc();
  uint64 oldsz = p->sz;

  // Allocate some pages at the next page boundary.
  // Make the first inaccessible as a stack guard.
  // Use the rest as the user stack.
  sz = PGROUNDUP(sz);
  // Linux 程序（尤其 shell）栈需求远大于 xv6 用户程序
  // Native xv6 programs keep the usual one-page stack.  Linux ABI programs
  // (including dynamically linked PIE + ld.so) need a much larger stack.
  int linux_abi = hasinterp || first_load_va >= 0x10000 || elf.entry >= 0x10000;
  int nstack = linux_abi ? 65 : USERSTACK;
  if((sz1 = uvmalloc(pagetable, sz, sz + (nstack+1)*PGSIZE, PTE_W)) == 0)
    goto bad;
  sz = sz1;
  uvmclear(pagetable, sz-(nstack+1)*PGSIZE);
  sp = sz;
  stackbase = sp - nstack*PGSIZE;

  // Copy argument strings into new stack, remember their
  // addresses in ustack[].
  for(argc = 0; argv[argc]; argc++) {
    if(argc >= MAXARG)
      goto bad;
    sp -= strlen(argv[argc]) + 1;
    sp -= sp % 16; // riscv sp must be 16-byte aligned
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, argv[argc], strlen(argv[argc]) + 1) < 0)
      goto bad;
    ustack[argc] = sp;
  }
  ustack[argc] = 0;

  // 有解释器时，auxv 要放在 argv 之上（高地址），这样 ld.so 从
  // argv[argc]==NULL 之后就能顺序读到 AT_ENTRY 等。
  if(hasinterp){
    uint64 auxv[32];
    uint64 rnd_sp;
    char rnd[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    int ai = 0;
    uint64 lbias = main_shift;   // 主程序的装载偏移

    // ld.so 会把 AT_RANDOM 指向的 16 字节当作栈保护值；缺了它 canary
    // 是垃圾值，退出检查时会往随机地址写——正是之前 scause 0xd 的成因。
    sp -= sizeof(rnd);
    sp -= sp % 16;
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, rnd, sizeof(rnd)) < 0)
      goto bad;
    rnd_sp = sp;

    // 环境变量字符串必须先写到高地址，否则它夹在 envp 与 auxv 之间，
    // ld.so 顺序解析 auxv 时会读到字符串字节，AT_BASE 变成 0，
    // 于是把自己当成「被直接执行的 ld.so」并报 missing program name。
    char envid[] = "LD_LIBRARY_PATH=/mnt/glibc/lib:/mnt/glibc/usr/lib";
    uint64 envstr_sp;

    sp -= sizeof(envid);
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, envid, sizeof(envid)) < 0)
      goto bad;
    envstr_sp = sp;

    // ld.so 必须靠 AT_PHDR/AT_PHNUM 找到主程序的程序头，缺了就会按错误的
    // 基址重定位，表现为往 0x2ceee 这种未映射地址写。
    auxv[ai++] = 3;  auxv[ai++] = first_load_va + (elf.phoff - first_load_off);  // AT_PHDR
    auxv[ai++] = 4;  auxv[ai++] = sizeof(struct proghdr);     // AT_PHENT
    auxv[ai++] = 5;  auxv[ai++] = elf.phnum;                  // AT_PHNUM
    auxv[ai++] = 9;  auxv[ai++] = lbias + elf.entry;          // AT_ENTRY
    auxv[ai++] = 7;  auxv[ai++] = interp_base;                // AT_BASE
    auxv[ai++] = 6;  auxv[ai++] = PGSIZE;                     // AT_PAGESZ
    auxv[ai++] = 11; auxv[ai++] = 0;                          // AT_UID
    auxv[ai++] = 12; auxv[ai++] = 0;                          // AT_EUID
    auxv[ai++] = 25; auxv[ai++] = rnd_sp;                     // AT_RANDOM
    auxv[ai++] = 0;  auxv[ai++] = 0;                          // AT_NULL

    sp -= ai * sizeof(uint64);
    sp -= sp % 16;
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, (char *)auxv, ai * sizeof(uint64)) < 0)
      goto bad;

    // envp 数组紧跟 argv，再上才是 auxv（顺序不能变）。
    // 项目自带 /ld.so（xv6 ABI）的约定是 argv 之后直接就是 auxv：
    // 它用 auxv = argv + argc + 1 找 AT_ENTRY，不能夹 envp 数组。
    if(!xv6interp){
      uint64 envarr[2];

      envarr[0] = envstr_sp;
      envarr[1] = 0;
      sp -= sizeof(envarr);
      if(sp < stackbase)
        goto bad;
      if(copyout(pagetable, sp, (char *)envarr, sizeof(envarr)) < 0)
        goto bad;
    }
  }

  // 非解释器（Linux ABI 程序）需要在 argv[] 之后补 envp 结束符与 auxv，
  // 否则 glibc 的 _start 会读到垃圾指针。
  if(!hasinterp){
    uint64 auxv[20];
    uint64 rnd_sp;
    char rnd[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    int ai = 0;

    sp -= sizeof(rnd);
    sp -= sp % 16;
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, rnd, sizeof(rnd)) < 0)
      goto bad;
    rnd_sp = sp;

    auxv[ai++] = 3;  auxv[ai++] = first_load_va + (elf.phoff - first_load_off); // AT_PHDR
    auxv[ai++] = 5;  auxv[ai++] = elf.phnum;  // AT_PHNUM
    auxv[ai++] = 6;  auxv[ai++] = PGSIZE;     // AT_PAGESZ
    auxv[ai++] = 9;  auxv[ai++] = elf.entry; // AT_ENTRY
    auxv[ai++] = 11; auxv[ai++] = 0;         // AT_UID
    auxv[ai++] = 12; auxv[ai++] = 0;         // AT_EUID
    auxv[ai++] = 13; auxv[ai++] = 0;         // AT_GID
    auxv[ai++] = 14; auxv[ai++] = 0;         // AT_EGID
    auxv[ai++] = 16; auxv[ai++] = 0;         // AT_HWCAP
    auxv[ai++] = 25; auxv[ai++] = rnd_sp;    // AT_RANDOM
    auxv[ai++] = 0;  auxv[ai++] = 0;         // AT_NULL

    sp -= ai * sizeof(uint64);
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, (char *)auxv, ai * sizeof(uint64)) < 0)
      goto bad;

    // envp 结束符（在 argv 结束符之后、auxv 之前）
    uint64 zero = 0;
    sp -= sizeof(uint64);
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, (char *)&zero, sizeof(zero)) < 0)
      goto bad;
  }

  // push a copy of ustack[], the array of argv[] pointers.
  sp -= (argc+1) * sizeof(uint64);
  if(sp < stackbase)
    goto bad;
  if(copyout(pagetable, sp, (char *)ustack, (argc+1)*sizeof(uint64)) < 0)
    goto bad;

  // a0 and a1 contain arguments to user main(argc, argv)
  // argc is returned via the system call return
  // value, which goes in a0.
  // Linux ABI：sp 指向 argc 字，argv 紧随其后（glibc 的 _start 用 sp+8 当 argv）。
  // xv6 的约定是 sp 直接指向 argv，两者不同，这里按目标格式区分。
  {
    // Linux ABI 栈顶永远是 argc 字，argv 紧随其后；ld.so 的 _start 就是
    // 从 0(sp) 读 argc。之前 hasinterp 分支漏了 argc 字，ld.so 把 argv[0]
    // 当 argc 用，于是算出越界的 envp 指针（表现为 load page fault）。
    uint64 ac = argc;
    sp -= sizeof(uint64);
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, (char *)&ac, sizeof(ac)) < 0)
      goto bad;
    p->trapframe->a1 = sp + sizeof(uint64);
  }

  // Linux 静态程序入口在 0x10000 以上；xv6 用户程序链接在低地址。
  // 带解释器的一定是 Linux 程序；静态 Linux 程序入口在 0x10000 以上。
  // 这条标记决定 syscall 派发走 Linux 号表还是 xv6 号表，动态程序漏标会让
  // 小号 syscall（dup=23、mkdirat=34、faccessat=48、chdir=49）被当成 xv6 号。
  // 项目自带 /ld.so + xv6 ABI（dynhello）不是 Linux 程序：它的入口
  // 也在 0x10000 以上，不能只凭入口地址判 Linux。
  p->is_linux = hasinterp ? !xv6interp : (elf.entry >= 0x10000);

  // Save program name for debugging.
  for(last=s=path; *s; s++)
    if(*s == '/')
      last = s+1;
  safestrcpy(p->name, last, sizeof(p->name));
    
  // Commit to the user image.
  oldpagetable = p->pagetable;
  uint64 old_interp_base = p->interp_base, old_interp_size = p->interp_size;
  p->pagetable = pagetable;
  p->sz = sz;
  p->brk = sz;
  p->sigalrm_handler = 0;
  p->sigalrm_restorer = 0;
  p->sigint_handler = 0;
  p->sigint_restorer = 0;
  p->sigusr1_handler = 0;
  p->sigusr1_restorer = 0;
  p->sig_pending = 0;
  p->alarm_expiry = 0;
  p->alarm_interval = 0;
  p->sig_active = 0;
  p->sig_saved_valid = 0;
  p->interp_base = interp_base;
  p->interp_size = interp_size;
  uint64 entry = hasinterp ? interp_entry : elf.entry;
#ifdef ARCH_LOONGARCH
  p->trapframe->era = entry;  // initial program counter
#else
  p->trapframe->epc = entry + (hasinterp ? 0 : main_shift);  // initial program counter
#endif
  p->trapframe->sp = sp; // initial stack pointer
  memset(p->fp, 0, sizeof(p->fp));
  p->fcsr = 0;
#ifdef ARCH_LOONGARCH
  memset(p->vs, 0, sizeof(p->vs));
#endif

  // close-on-exec：Linux 程序（ash 等）依赖它把管道端关掉，否则对端永远等不到 EOF。
  close_cloexec(p);

  if(old_interp_size)
    uvmunmap(oldpagetable, old_interp_base, old_interp_size/PGSIZE, 1);
  proc_freepagetable(oldpagetable, oldsz);

  return argc; // this ends up in a0, the first argument to main(argc, argv)

 bad:
  if(pagetable){
    if(interp_size)
      uvmunmap(pagetable, interp_base, interp_size/PGSIZE, 1);
    proc_freepagetable(pagetable, sz);
  }
  if(ip){
    iunlockput(ip);
    end_op();
  }
  return -1;
}

// Load an ELF program segment into pagetable at virtual address va.
// va must be page-aligned
// and the pages from va to va+sz must already be mapped.
// Returns 0 on success, -1 on failure.
static int
loadseg(pagetable_t pagetable, uint64 va, struct inode *ip, uint offset, uint sz)
{
  uint i, n;
  uint64 pa;

  // Linux 允许 p_vaddr 非页对齐（与 p_offset 同余），所以要按页内偏移
  // 逐段拷贝；原来的实现假设 va 页对齐，会把数据写到页首。
  for(i = 0; i < sz; ){
    uint64 cur = va + i;
    uint64 delta = cur % PGSIZE;

    pa = walkaddr(pagetable, cur);
    if(pa == 0)
      panic("loadseg: address should exist");
    n = PGSIZE - delta;
    if(sz - i < n)
      n = sz - i;
    pa += delta;
#ifdef ARCH_LOONGARCH
    pa |= DMWIN_MASK;
#endif
    ilock(ip);
    int rr = vfs_readi(ip, 0, (uint64)pa, offset + i, n);
    iunlock(ip);
    if(rr != n)
      return -1;
    i += n;
  }

  return 0;
}
