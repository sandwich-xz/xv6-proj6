# P14 — glibc busybox 52/55 → 55/55：statfs/sysinfo 越界写破坏 stack canary（2026-12-26）

## 1. 原先的缺口

P9 的完整官方盘只跑到 musl 组；P8 的 busybox 55/55 是 musl 的结果。
`最终状态.md` §13 中 "glibc busybox 原超时未复核" 一直没有补测。

## 2. 复测结果（修复前）

用最新源码（`20549b7`，P11 之后）的顶层 `kernel-rv` / `disk.img`，x0 为官方 RISC-V
盘的裁剪副本 `/tmp/g15-busybox-glibc-rv.img`（只保留 `/glibc/busybox_testcode.sh`），
按官方 QEMU 布局运行：

- 组正常结束：`autorun: done busybox_testco timedout=0 status=0`；
- **52 success / 3 fail**；失败项：`df`、`uptime`、`free`；
- 三个命令都先打印了正常结果，随后输出
  `*** stack smashing detected ***: terminated` 和 `Unknown signal 127 (core dumped)`。
- 日志：`tests/evidence/p14-busybox-glibc-before-fix.log`。

## 3. 根因与修复

`src/kernel/syslinux.c` 中两个兼容系统调用把结构体大小写死成了 128 字节：

- `statfs`/`fstatfs`：riscv64 Linux `struct statfs` 是 **120 字节**，原代码
  `uchar st[128]` 并且 copyout 128 字节 → 越界写 8 字节；
- `sysinfo`：riscv64 Linux `struct sysinfo` 是 **112 字节**，原代码
  `uchar si[128]` 并 copyout 128 字节 → 越界写 16 字节。

glibc 的 stack canary 正好位于调用者栈帧中，于是 `df`/`uptime`/`free` 打印完结果后
在函数返回时被检测到 stack smashing 而终止。musl busybox 没有在同一位置触发 canary，
所以之前的 musl 55/55 没有暴露这个问题。

修复（`src/kernel/syslinux.c`）：

```c
uchar st[120]; // sizeof(struct statfs) on riscv64
uchar si[112]; // sizeof(struct sysinfo) on riscv64
```

## 4. 修复后验证

- `make all`：RISC-V 与 LoongArch 都编译成功；
- RISC-V `usertests -q`：`ALL TESTS PASSED`；
- glibc busybox（同一裁剪盘、官方 QEMU 布局）：
  **55 success / 0 fail**，`autorun: done busybox_testco timedout=0 status=0`；
- 复跑 musl busybox 盘（`/tmp/sdcard-busybox.img`，含 basic + lua）：
  musl busybox **55/55**，basic/lua 各 4 组均 `timedout=0`，无 panic。
- LoongArch glibc busybox（官方 LA 盘同样只保留 `/glibc/busybox_testcode.sh`，
  `kernel-la`/`disk-la.img`，官方 LA QEMU 布局）：**55/55 success**，0 fail，
  `autorun: done busybox_testco timedout=0 status=0`。

证据：

- `tests/evidence/p14-busybox-glibc-before-fix.log`（52/55，stack smashing）
- `tests/evidence/p14-busybox-glibc-after.log`（55/55）
- `tests/evidence/p14-busybox-glibc-meta.txt`
- `tests/evidence/p14-busybox-musl-after.log`（musl busybox 回归 55/55）
- `tests/evidence/p14-usertests-riscv.log`（ALL TESTS PASSED）
- `tests/evidence/p14-busybox-glibc-la.log`（LoongArch glibc busybox 55/55）

## 5. 说明

- RISC-V 与 LoongArch 的 glibc busybox 均验证 **55/55**；LoongArch musl busybox
  先前已 55/55。
- 这个修复减少了两个系统调用的 copyout 长度，没有改动成功路径的数据内容；
  musl 回归和 usertests 已覆盖。
