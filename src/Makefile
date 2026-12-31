K=kernel
U=user
ARCH ?= riscv

COMMON_OBJS = \
  $K/console.o \
  $K/rng.o \
  $K/virtio_rng.o \
  $K/ksm4.o \
  $K/printf.o \
  $K/uart.o \
  $K/kalloc.o \
  $K/spinlock.o \
  $K/string.o \
  $K/main.o \
  $K/syscall.o \
  $K/sysproc.o \
  $K/bio.o \
  $K/block.o \
  $K/fs.o \
  $K/ext2.o \
  $K/fat32.o \
  $K/ext4.o \
  $K/vfs.o \
  $K/log.o \
  $K/sleeplock.o \
  $K/file.o \
  $K/pipe.o \
  $K/exec.o \
  $K/sysfile.o \
  $K/syslinux.o \
  $K/netdev.o \
  $K/ether.o \
  $K/arp.o \
  $K/ip.o \
  $K/icmp.o \
  $K/udp.o \
  $K/tcp.o \
  $K/socket.o \
  $K/sysnet.o \
  $K/virtio_net.o

ifeq ($(ARCH),riscv)
ARCH_OBJS = \
  $K/entry.o \
  $K/start.o \
  $K/vm.o \
  $K/proc.o \
  $K/swtch.o \
  $K/trampoline.o \
  $K/trap.o \
  $K/kernelvec.o \
  $K/hal.o \
  $K/plic.o \
  $K/virtio_disk.o
KERNEL_LD = $K/kernel.ld
USER_LD = $U/user.ld
ARCH_CFLAGS = -DARCH_RISCV -mcmodel=medany
ARCH_ASFLAGS =
QEMU = qemu-system-riscv64
else ifeq ($(ARCH),loongarch)
ARCH_OBJS = \
  $K/arch/loongarch/entry.o \
  $K/arch/loongarch/start.o \
  $K/arch/loongarch/vm.o \
  $K/proc.o \
  $K/arch/loongarch/swtch.o \
  $K/arch/loongarch/uservec.o \
  $K/arch/loongarch/kernelvec.o \
  $K/arch/loongarch/tlbrefill.o \
  $K/arch/loongarch/merror.o \
  $K/arch/loongarch/trap.o \
  $K/arch/loongarch/hal.o \
  $K/arch/loongarch/apic.o \
  $K/arch/loongarch/extioi.o \
$K/arch/loongarch/virtio_pci.o \
  $K/arch/loongarch/virtio_net_pci.o \
  $K/arch/loongarch/virtio_rng_pci.o \
  $K/virtio_disk.o
KERNEL_LD = $K/arch/loongarch/kernel.ld
USER_LD = $K/arch/loongarch/user.ld
ARCH_CFLAGS = -DARCH_LOONGARCH -I$K -I$K/arch/loongarch -march=loongarch64 -mabi=lp64s
ARCH_ASFLAGS = -DARCH_LOONGARCH -I$K -I$K/arch/loongarch -march=loongarch64 -mabi=lp64s
QEMU = qemu-system-loongarch64
else
$(error unsupported ARCH=$(ARCH))
endif

OBJS = $(ARCH_OBJS) $(COMMON_OBJS)
ARCH_STAMP = .arch-$(ARCH)

$(ARCH_STAMP):
	rm -f */*.o */*/*.o */*.d */*/*.d
	rm -f .arch-*
	touch $@

$(OBJS): $(ARCH_STAMP)

%.o: $(ARCH_STAMP)

# riscv64-unknown-elf- or riscv64-linux-gnu-
# perhaps in /opt/riscv/bin
#TOOLPREFIX = 

# Try to infer the correct TOOLPREFIX if not set
ifndef TOOLPREFIX
ifeq ($(ARCH),riscv)
TOOLPREFIX := $(shell if riscv64-unknown-elf-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-unknown-elf-'; \
	elif riscv64-elf-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-elf-'; \
	elif riscv64-linux-gnu-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-linux-gnu-'; \
	elif riscv64-unknown-linux-gnu-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-unknown-linux-gnu-'; \
	else echo "***" 1>&2; \
	echo "*** Error: Couldn't find a riscv64 version of GCC/binutils." 1>&2; \
	echo "*** To turn off this error, run 'gmake TOOLPREFIX= ...'." 1>&2; \
	echo "***" 1>&2; exit 1; fi)
else ifeq ($(ARCH),loongarch)
TOOLPREFIX := $(shell if loongarch64-linux-gnu-objdump -i >/dev/null 2>&1; \
	then echo 'loongarch64-linux-gnu-'; \
	elif loongarch64-unknown-linux-gnu-objdump -i >/dev/null 2>&1; \
	then echo 'loongarch64-unknown-linux-gnu-'; \
	else echo ''; fi)
endif
endif

ifeq ($(ARCH),loongarch)
ifeq ($(TOOLPREFIX),)
$(error Couldn't find a loongarch64 GCC/binutils; set TOOLPREFIX=... ARCH=loongarch)
endif
endif

MIN_QEMU_VERSION = 7.2

ifeq ($(ARCH),loongarch)
CC := $(shell if command -v $(TOOLPREFIX)gcc >/dev/null 2>&1; \
	then echo $(TOOLPREFIX)gcc; \
	elif command -v $(TOOLPREFIX)gcc-14 >/dev/null 2>&1; \
	then echo $(TOOLPREFIX)gcc-14; \
	else echo $(TOOLPREFIX)gcc; fi)
else
CC = $(TOOLPREFIX)gcc
endif
AS = $(TOOLPREFIX)gas
LD = $(TOOLPREFIX)ld
OBJCOPY = $(TOOLPREFIX)objcopy
OBJDUMP = $(TOOLPREFIX)objdump

CFLAGS = -Wall -Werror -O -fno-omit-frame-pointer -ggdb -gdwarf-2
CFLAGS += -MD
CFLAGS += $(ARCH_CFLAGS)
CFLAGS += -ffreestanding
CFLAGS += -fno-common -nostdlib
CFLAGS += -fno-builtin-strncpy -fno-builtin-strncmp -fno-builtin-strlen -fno-builtin-memset
CFLAGS += -fno-builtin-memmove -fno-builtin-memcmp -fno-builtin-log -fno-builtin-bzero
CFLAGS += -fno-builtin-strchr -fno-builtin-exit -fno-builtin-malloc -fno-builtin-putc
CFLAGS += -fno-builtin-free
CFLAGS += -fno-builtin-memcpy -Wno-main
CFLAGS += -fno-builtin-printf -fno-builtin-fprintf -fno-builtin-vprintf
CFLAGS += -I.
CFLAGS += $(shell $(CC) -fno-stack-protector -E -x c /dev/null >/dev/null 2>&1 && echo -fno-stack-protector)

# Disable PIE when possible (for Ubuntu 16.10 toolchain)
ifneq ($(shell $(CC) -dumpspecs 2>/dev/null | grep -e '[^f]no-pie'),)
CFLAGS += -fno-pie -no-pie
endif
ifneq ($(shell $(CC) -dumpspecs 2>/dev/null | grep -e '[^f]nopie'),)
CFLAGS += -fno-pie -nopie
endif

LDFLAGS = -z max-page-size=4096

$K/kernel: $(OBJS) $(KERNEL_LD)
	$(LD) $(LDFLAGS) -T $(KERNEL_LD) -o $K/kernel $(OBJS) 
	$(OBJDUMP) -S $K/kernel > $K/kernel.asm
	$(OBJDUMP) -t $K/kernel | sed '1,/SYMBOL TABLE/d; s/ .* / /; /^$$/d' > $K/kernel.sym

$K/%.o: $K/%.S
	$(CC) $(ARCH_ASFLAGS) -g -c -o $@ $<

tags: $(OBJS)
	etags kernel/*.S kernel/*.c

ULIB = $U/ulib.o $U/usys.o $U/printf.o $U/umalloc.o

$(ULIB): $(ARCH_STAMP)

_%: %.o $(ULIB) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) -o $@ $< $(ULIB)
	$(OBJDUMP) -S $@ > $*.asm
	$(OBJDUMP) -t $@ | sed '1,/SYMBOL TABLE/d; s/ .* / /; /^$$/d' > $*.sym

# 动态链接器：链接在 0x30000000，ET_EXEC，免去自举重定位
$U/ld.so: $U/ldstub.o $(ULIB) $U/ld.ld
	$(LD) $(LDFLAGS) -T $U/ld.ld -o $@ $U/ldstub.o $(ULIB)

# 带 PT_INTERP 的可执行文件（用默认链接脚本，程序头才会被 LOAD 段覆盖）
$U/_dynhello: $U/dynhello.o $(ULIB) $U/libmath.so $U/dyn.ld
	$(LD) $(LDFLAGS) -T $U/dyn.ld --dynamic-linker=/ld.so --no-as-needed -o $@ $U/dynhello.o $(ULIB) $U/libmath.so

$U/usys.S : $U/usys.pl
	perl $U/usys.pl > $U/usys.S

$U/usys.o : $U/usys.S
	$(CC) $(CFLAGS) -c -o $U/usys.o $U/usys.S

$U/_forktest: $U/forktest.o $(ULIB)
	# forktest has less library code linked in - needs to be small
	# in order to be able to max out the proc table.
	$(LD) $(LDFLAGS) -N -e main -Ttext 0 -o $U/_forktest $U/forktest.o $U/ulib.o $U/usys.o
	$(OBJDUMP) -S $U/_forktest > $U/forktest.asm

mkfs/mkfs: mkfs/mkfs.c $K/fs.h $K/param.h
	gcc -I. -o mkfs/mkfs mkfs/mkfs.c

mkfs/mkfat32: mkfs/mkfat32.c
	gcc -Wall -Werror -O -o mkfs/mkfat32 mkfs/mkfat32.c

# Prevent deletion of intermediate files, e.g. cat.o, after first build, so
# that disk image changes after first build are persistent until clean.  More
# details:
# http://www.gnu.org/software/make/manual/html_node/Chained-Rules.html
.PRECIOUS: %.o

UPROGS=\
	$U/_cat\
	$U/_echo\
	$U/_forktest\
	$U/_grep\
	$U/_init\
	$U/_autorun\
	$U/_kill\
	$U/_ln\
	$U/_ls\
	$U/_mkdir\
	$U/_mount\
	$U/_umount\
	$U/_umountstress\
	$U/_rm\
	$U/_sh\
	$U/_stressfs\
	$U/_hello\
	$U/_test1\
	$U/_test2\
	$U/_unlinkopen\
	$U/_bigfile\
	$U/_vfsbench\
	$U/_usertests\
	$U/_grind\
	$U/_wc\
	$U/_zombie\
	$U/_udptest\
	$U/_tcptest\
	$U/_dltest\
	$U/_dynhello\
	$U/_readtest\
	$U/_netbench\
	$U/_logstress\
	$U/_forphan\
	$U/_dorphan\
	$U/_binsleep\
	$U/_bincp\
	$U/_binbasename\
	$U/_bintrue\
	$U/_binfalse\
	$U/_secclient\
	$U/_secserver\
	$U/_sectest\
	$U/_nettest2\
	$U/_ksectest\

ifeq ($(ARCH),riscv)
# linuxhello.c contains raw RISC-V Linux syscall assembly.
UPROGS += $U/_linuxhello
UPROGS += $U/_lxrun
endif

EXT2IMG = ext2.img
BB ?= $(HOME)/oscomp/tools/busybox-1.36.1/busybox
SHTEST ?= ../tests/shtest.sh
EXT2_BLOCKS = 8192
FAT32IMG = fat32.img

# 这两个 Linux ABI 测试二进制是 RISC-V 程序，且用硬编码的 riscv64 交叉编译器
# 生成；LoongArch 构建不应因此依赖 riscv64-linux-gnu-gcc。
ifeq ($(ARCH),riscv)
EXT2_LINUX_DEPS = user/static-hello-linux user/asm-hello-linux
else
EXT2_LINUX_DEPS =
endif

$(EXT2IMG): hello.c $(EXT2_LINUX_DEPS) $K/param.h
	@command -v mkfs.ext2 >/dev/null || { echo "missing mkfs.ext2 (install e2fsprogs)"; exit 1; }
	@command -v debugfs >/dev/null || { echo "missing debugfs (install e2fsprogs)"; exit 1; }
	rm -f $(EXT2IMG)
	dd if=/dev/zero of=$(EXT2IMG) bs=1024 count=$(EXT2_BLOCKS)
	mkfs.ext2 -F -q -b 1024 -I 128 -m 0 $(EXT2IMG)
	debugfs -w -R "write hello.c hello.c" $(EXT2IMG)
ifeq ($(ARCH),riscv)
	debugfs -w -R "write user/static-hello-linux hello" $(EXT2IMG)
	debugfs -w -R "write user/asm-hello-linux asmhello" $(EXT2IMG)
endif
	debugfs -w -R "write hello.c verylongfilename.txt" $(EXT2IMG)
	@if [ -x "$(BB)" ]; then debugfs -w -R "write $(BB) busybox" $(EXT2IMG); fi
	@if [ -f "$(SHTEST)" ]; then debugfs -w -R "write $(SHTEST) t1.sh" $(EXT2IMG); fi
	dd if=/dev/zero bs=1024 count=1024 of=hostbig.bin 2>/dev/null
	debugfs -w -R "write hostbig.bin hostbig.bin" $(EXT2IMG)
	rm -f hostbig.bin

$(FAT32IMG): mkfs/mkfat32 $K/param.h
	rm -f $(FAT32IMG)
	mkfs/mkfat32 $(FAT32IMG)

# 国密安全通道库（用户态 libsec）
SEC_OBJS = \
	$U/libsec/sm3.o \
	$U/libsec/sm4.o \
	$U/libsec/sm2.o \
	$U/libsec/sha256.o \
	$U/libsec/aes.o \
	$U/libsec/chacha20.o \
	$U/libsec/sec.o

$U/_secclient: $U/secclient.o $U/sec_common.o $(SEC_OBJS) $(ULIB) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) -s -o $@ $U/secclient.o $U/sec_common.o $(SEC_OBJS) $(ULIB)
	$(OBJDUMP) -S $@ > $U/secclient.asm

$U/_secserver: $U/secserver.o $U/sec_common.o $(SEC_OBJS) $(ULIB) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) -s -o $@ $U/secserver.o $U/sec_common.o $(SEC_OBJS) $(ULIB)
	$(OBJDUMP) -S $@ > $U/secserver.asm

$U/_sectest: $U/sectest.o $U/sec_common.o $(SEC_OBJS) $(ULIB) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) -s -o $@ $U/sectest.o $U/sec_common.o $(SEC_OBJS) $(ULIB)
	$(OBJDUMP) -S $@ > $U/sectest.asm

$U/_ksectest: $U/ksectest.o $U/sec_common.o $(SEC_OBJS) $(ULIB) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) -s -o $@ $U/ksectest.o $U/sec_common.o $(SEC_OBJS) $(ULIB)
	$(OBJDUMP) -S $@ > $U/ksectest.asm

tests/test1: $U/_test1
	ln -sf ../user/_test1 $@

tests/test2: $U/_test2
	ln -sf ../user/_test2 $@

tests/hello: $U/_hello
	ln -sf ../user/_hello $@

$U/libmath.so: $U/libmath.c
	$(CC) $(ARCH_CFLAGS) -O -Wall -fPIC -shared -nostdlib -ffreestanding -Wl,-soname,libmath.so -o $@ $U/libmath.c

fs.img: mkfs/mkfs README hello.c tests/cmds.sh tests/hello.c tests/test1 tests/test2 tests/hello $U/libmath.so $U/ld.so $(UPROGS) $(EXT2IMG) $(FAT32IMG)
	mkfs/mkfs fs.img README hello.c tests/cmds.sh tests/hello.c tests/test1 tests/test2 tests/hello $U/libmath.so $U/ld.so $(UPROGS)
	cat $(EXT2IMG) >> fs.img
	cat $(FAT32IMG) >> fs.img

-include kernel/*.d kernel/arch/loongarch/*.d user/*.d

clean: 
	rm -f *.tex *.dvi *.idx *.aux *.log *.ind *.ilg \
	*/*.o */*/*.o */*/*/*.o */*.d */*/*.d */*/*/*.d \
	*/*.asm */*/*.asm */*/*/*.asm */*.sym */*/*.sym */*/*/*.sym \
	$K/kernel fs.img \
	.arch-* \
	$(EXT2IMG) \
	$(FAT32IMG) \
	mkfs/mkfs mkfs/mkfat32 .gdbinit \
	$U/libmath.so \
	tests/test1 tests/test2 tests/hello \
        $U/usys.S \
	$(UPROGS)

# try to generate a unique GDB port
GDBPORT = $(shell expr `id -u` % 5000 + 25000)
# QEMU's gdb stub command line changed in 0.11
QEMUGDB = $(shell if $(QEMU) -help | grep -q '^-gdb'; \
	then echo "-gdb tcp::$(GDBPORT)"; \
	else echo "-s -p $(GDBPORT)"; fi)
ifndef CPUS
CPUS := 3
endif

ifeq ($(ARCH),loongarch)
QEMUOPTS = -machine virt -kernel $K/kernel -m 1G -smp $(CPUS) -nographic -no-reboot
QEMUOPTS += -device virtio-net-pci,netdev=n0,disable-legacy=on
QEMUOPTS += -netdev user,id=n0,hostfwd=udp::7777-:7777,hostfwd=tcp::7778-:7778
QEMUOPTS += -drive file=fs.img,if=none,format=raw,id=x0
QEMUOPTS += -device virtio-blk-pci,drive=x0,disable-legacy=on,vectors=0
else
QEMUOPTS = -machine virt -bios default -kernel $K/kernel -m 128M -smp $(CPUS) -nographic
QEMUOPTS += -drive file=fs.img,if=none,format=raw,id=x0
QEMUOPTS += -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
QEMUOPTS += -device virtio-net-device,netdev=n0,bus=virtio-mmio-bus.1
QEMUOPTS += -netdev user,id=n0,hostfwd=udp::7777-:7777,hostfwd=tcp::7778-:7778
endif

qemu: check-qemu-version $K/kernel fs.img
	$(QEMU) $(QEMUOPTS)

.gdbinit: .gdbinit.tmpl-riscv
	sed "s/:1234/:$(GDBPORT)/" < $^ > $@

qemu-gdb: $K/kernel .gdbinit fs.img
	@echo "*** Now run 'gdb' in another window." 1>&2
	$(QEMU) $(QEMUOPTS) -S $(QEMUGDB)

print-gdbport:
	@echo $(GDBPORT)

QEMU_VERSION := $(shell $(QEMU) --version | head -n 1 | sed -E 's/^QEMU emulator version ([0-9]+\.[0-9]+)\..*/\1/')
check-qemu-version:
	@if [ "$(shell echo "$(QEMU_VERSION) >= $(MIN_QEMU_VERSION)" | bc)" -eq 0 ]; then \
		echo "ERROR: Need qemu version >= $(MIN_QEMU_VERSION)"; \
		exit 1; \
	fi

# Linux ABI 测试程序：用宿主交叉 gcc 静态编译，不链接 xv6 libc

ifeq ($(ARCH),riscv)
# Linux 静态二进制（556KB，放不进 xv6fs，写进 ext2 分区）
user/static-hello-linux: user/statichello.c
	riscv64-linux-gnu-gcc -static -no-pie -O1 -o $@ $<

# 纯汇编 Linux 二进制（不依赖 libc），用于隔离内核 ABI 与 glibc 启动假设
user/asm-hello-linux: user/asmhello.S
	riscv64-linux-gnu-gcc -nostdlib -static -no-pie -Wl,-e,_start -o $@ $<
endif
