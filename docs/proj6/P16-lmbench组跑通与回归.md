# P16 lmbench 组跑通与回归（2026-12-26）

> 日期：2026-12-26。范围：H4（busybox）、H7（lmbench）。证据在 `tests/evidence/p16-*`；所有测试均使用 `snapshot=on`，未修改官方 4GB 盘。
>
> 位置说明：队友的 P12（lmbench 在 FPU 修复后复测仍停滞）与 P13（初步跟踪）记录的是本修复前的状态；P14/P15 独立修复了 statfs/sysinfo 越界和字段。本文件给出最终 lmbench 跑通与综合回归，关于“lmbench 仍阻塞”的结论以 P16 为准。

## 1. 结论

| 项目 | RISC-V | LoongArch | 证据 |
| --- | --- | --- | --- |
| busybox-glibc（裁剪官方盘） | **55/55 success**，组正常结束 | **55/55 success**，组正常结束 | `p16-rv-glibc-busybox.log` / `p16-la-glibc-busybox.log` |
| busybox-musl（裁剪官方盘） | **55/55 success** | **55/55 success** | `p16-rv-musl-busybox.log` / `p16-la-musl-busybox.log` |
| lmbench-musl（裁剪官方盘，官方脚本原样执行） | **组完整结束**，`timedout=0 status=0`，约 1711 s | **组完整结束**，`timedout=0 status=0`，约 41 分钟（12:35:11 开始） | `p16-rv-lmbench-musl.log` / `p16-la-lmbench-musl.log` |
| usertests -q（RISC-V 根盘） | `ALL TESTS PASSED` | 本轮未跑 | `p16-rv-usertests.log` |
| iperf RISC-V（裁剪盘 3 轮） | 3/3 pass，每轮 6 success / 0 fail | 本轮未跑 | `p16-rv-iperf-trials.txt` |

说明：lmbench 这份结果来自**只保留 musl lmbench 脚本的裁剪官方盘**，不是完整官方盘的全组结果；完整盘里 lmbench 之后的 glibc、unixbench、iozone、ltp 尚未重跑。另外官方 lmbench 脚本本身只执行命令并打印数值，不检查每项测量的正确性，见第 5 节。

## 2. 验证环境

- 官方盘：`sdcard-rv.img` sha256 `95973543…e378b8`，`sdcard-la.img` sha256 `1aa79d03…b85b50`（与 `p3-official-disks.sha256` 一致）。
- 本轮 lmbench 裁剪盘：`trim-rv-lmbench-musl.img` sha256 `193da499…d631`，`trim-la-lmbench-musl.img` sha256 `e146bd80…3739`；均用 `debugfs` 删除其他 `*_testcode.sh`，只保留 `/musl/lmbench_testcode.sh`。
- RISC-V QEMU：`-m 128M -smp 3 -nographic -no-reboot`，`kernel-rv` + `disk.img`（x1）+ 官方裁剪盘（x0，`snapshot=on`）。
- LoongArch QEMU：`-m 1G -smp 3 -nographic -no-reboot`，`kernel-la` + `disk-la.img` + 官方裁剪盘，virtio-pci、`disable-legacy=on`、`vectors=0`。
- 产物与证据哈希见 `tests/evidence/p16-hashes.txt`。

## 3. glibc busybox：statfs/sysinfo 结构体越界

现象：glibc busybox 的 `df`、`uptime`、`free` 报 `*** stack smashing detected ***` 并失败；musl 版无栈保护故不暴露。

根因：

- riscv64/LoongArch Linux 的 `struct statfs` 为 120 字节，`struct sysinfo` 为 112 字节；兼容层原来分别写了 128 字节，覆盖调用者栈帧。
- `sysinfo` 的 `totalram`/`freeram` 还在 +16/+24，正确偏移是 +32/+40。
- 用交叉编译 + objdump 核对结构体大小和偏移后改为精确写入。

结果：RISC-V 与 LoongArch glibc busybox 均 **55/55**，`df`、`uptime`、`free` 恢复通过。

## 4. lmbench 从“卡在 latency measurements”到整组完成

按发现顺序，根因链如下：

1. **select/pselect/ppoll 对管道一律报可读**：`l_fd_readable()` 对非 socket fd 直接返回 1。lmbench 的 benchmp 子进程在空控制管道上提前 `read()`，父进程等子进程的 ready 字节，两者死锁。新增 `pipe_readable()/pipe_writable()`，按管道空/满和写端是否关闭真实返回。
2. **`getppid()` 硬编码返回 1**：`benchmp_interval` 把 `getppid()==1` 当作父进程已死，执行 cleanup 后退出，父进程永久等结果管道。改为返回 `p->parent ? p->parent->pid : 1`。
3. **`getrlimit` 写 64 字节到 16 字节 `struct rlimit`**：破坏 `lat_select` 的 `morefds()` 栈；同时 `prlimit64` 不返回旧值。按 16 字节写回并把 `NOFILE` 同步给 rlimit。
4. **缺 `/dev/zero`**：`lat_syscall read` 输出 -1。新增 ZERO(5) 设备，init 创建 `/dev/zero`；读返回零、写丢弃。
5. **Linux `mkdir` 未返回 EEXIST**：busybox 的 `mkdir -p` 按组件从 `/` 开始调用 mkdir，只把 EEXIST/EISDIR 当作“已存在”；原先返回 EPERM 使所有绝对 `mkdir -p` 失败。现在已存在路径返回 `-EEXIST`。
6. **`utimensat` 对不存在路径返回 0**：busybox `touch` 先调 `utimensat`，误以为成功而不创建文件，导致 lmbench 的 `stat/fstat/open /var/tmp/lmbench` 全部 ENOENT。改为不存在返回 `-ENOENT`。
7. **信号**：`kill(me, 0)` 原先会被 `kkill()` 当成杀进程；SIGUSR1 未保存也未投递。新增 `ksignal()`（sig 0 只探测；SIGUSR1 置 pending 并唤醒），`rt_sigaction` 保存 SIGUSR1 handler，`sigdeliver` 复用现有 trampoline 投递 SIGUSR1。
8. **文件/内存测试的基础设施**：
   - `lseek(SEEK_END)` 未处理 whence=2，导致 lat_mmap 报 `Input file too small`；
   - `munmap` 原来是空操作，lat_pagefault/lat_mmap 每轮 mmap 1 MB 不断增大进程内存直至耗尽；实现真实解除映射并在栈顶收缩 `p->sz`；
   - 补 `msync`(227)、`fsync/fdatasync`(82/83) 为成功；
   - `cp` 支持目标为目录，`cp hello /tmp` 可生成 `/tmp/hello`。
9. **根 fs 空间与 inode 限制**：xv6 根盘只有 4 MB、200 个 inode、单文件最大 268 KB，lmbench 要写 1 MB 的 `/var/tmp/XXX` 并创建大量文件。Linux ABI 层把 `/var/tmp` 重定向到官方 ext4 盘的 `/mnt/musl/var/tmp`（init 在挂载后 mkdir 建立），重定向覆盖 openat/newfstatat/statx/mkdirat/unlinkat/renameat/faccessat/utimensat/readlinkat；LA 的 busybox 走 `statx`，因此单独补了 statx 重定向。
10. **`tempnam` 依赖 `readlinkat` 返回 ENOENT**：`readlinkat` 原来一律返回 -1/EPERM，tempnam 找不到“空闲名字”而失败。改为不存在返回 `-ENOENT`、存在但非符号链接返回 `-EINVAL`。
11. **lat_ctx 需要 96 个进程和约 192 个管道 fd**：把 `NPROC` 64→160、`NOFILE` 128→512、`NFILE` 200→1024，`getrlimit` 上限同步为 NOFILE。
12. **init 在根盘创建 `/mnt/musl/var`、`/mnt/musl/var/tmp`**：LA 官方 ext4 根目录带 extent 且已满，e4_dir_add 无法向它加目录项；`/mnt/musl` 已被 busybox 测试证明可写，因此选它作为 tmp 目标。

## 5. 已知限制与未做

- 本结果只证明 **musl lmbench 组在裁剪盘上完整跑完**（组 END、`autorun: done ... timedout=0`）；不是完整盘全组通过，也没有重跑 glibc lmbench。
- 测量数值不能当性能结论：xv6 定时器 10 Hz，兼容层实现也不追求 Linux 级精度；日志中 `Simple stat/open` 达到毫秒级，LA 的 `Pagefaults` 甚至出现负值。
- `lat_ctx` 在最终两次/上周期的输出里只打印了部分进程数行（RV 最终日志为 2/4/32/64，LA 为 2/4/64）；`lat_ctx` 只在计算时间大于 0 时打印，说明部分行被跳过，但组仍正常结束。之前一轮 RV（改 `/var/tmp` 目标路径前）打印了 2~96 全部行。
- `/var/tmp` 重定向依赖官方 ext4 盘已挂载到 `/mnt` 且 `/mnt/musl` 可写；它只影响 Linux ABI 路径，不改 xv6 原生 fs。未改官方盘（QEMU `snapshot=on`）。
- 本轮没有重跑 musl/glibc libctest、LA iperf 或完整官方盘；它们在后续计划里仍需回归。

## 6. 复现要点

1. `make all` 生成 `kernel-rv`/`kernel-la`/`disk.img`/`disk-la.img`（Docker 镜像 `xv6-proj6`）。
2. 从官方 `sdcard-{rv,la}.img` 复制出裁剪盘，用 `debugfs -w -R 'rm /.../..._testcode.sh'` 只保留目标组脚本；本轮 lmbench 盘只留 `/musl/lmbench_testcode.sh`。
3. 按第 2 节的 QEMU 参数启动，官方裁剪盘作 x0、`disk.img`/`disk-la.img` 作 x1，`snapshot=on`。
4. 查看输出中的 `#### OS COMP TEST GROUP END lmbench-musl ####` 和 `autorun: done lmbench_testco timedout=0 status=0`；busybox 看 `testcase busybox ... success/fail` 及 `55 success`。
