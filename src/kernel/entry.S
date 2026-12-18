        # OpenSBI (qemu -bios default) enters the kernel in S-mode
        # at 0x80200000 and passes this hart's id in a0.
        # kernel.ld places _entry at 0x80200000.
.section .text
.global _entry
_entry:
        # set up a stack for C.
        # stack0 is declared in start.c,
        # with a 4096-byte stack per CPU.
        # sp = stack0 + ((hartid + 1) * 4096)
        la sp, stack0
        li t0, 1024*4
        addi a1, a0, 1
        mul t0, t0, a1
        add sp, sp, t0
        # keep each CPU's hartid in its tp register, for cpuid().
        mv tp, a0
        # jump to start_s() in start.c
        call start_s
spin:
        j spin
