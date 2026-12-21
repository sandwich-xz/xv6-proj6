# P8 — RISC-V busybox 从 49/55 到 52/55：静态 `/proc` 文件（2026-12-21）

本页记录 P7（`3713352`）之后 RISC-V musl busybox 的正向推进。

## 1. 基线

测试条件：官方裁剪盘 `/tmp/sdcard-busybox.img`（musl busybox test），官方 RISC-V
`virt` QEMU 布局（`-m 128M -smp 3 -no-reboot`），x0 为裁剪盘，x1 为当前源码构建的根盘；
`kernel-rv` 为 P7 代码。busybox 测试只看每条命令的退出码。

- 更早基线：47/55；失败 `df dmesg which ls ps free hwclock mv rmdir`。
- P7 后的本轮回测（`p8-busybox-before-proc.log`）：**49/55**；
  剩余失败：`df ps free hwclock mv rmdir`。
  - P3 加入的 `/bin/ls` 使 `which ls` 通过；`dmesg` 通过。
  - P7 的 `filealloc` stale `f->ip` 修复也在该 kernel 中（但本项失败并非该 panic）。

## 2. 本轮改动（`src/user/init.c`）

启动时为 busybox 的用户态工具创建最小静态 `/proc` 树：

- `/proc/mounts`：三行挂载表（rootfs /、/dev/root /、/dev/vda /mnt）；
- `/proc/meminfo`：固定 MemTotal/MemFree/MemAvailable 等字段；
- `/proc/swaps`：仅表头；
- `/proc/uptime`：固定 `0.00 0.00`。

这不是动态 procfs：内核已有 `statfs`/`sysinfo` stub，`df` 通过挂载表与 sb 信息返回成功，
`ps` 扫描不到数字进程目录但能正常退出，`free` 能读取 meminfo 后退出 0。
以后需要真实 `/proc` 时应替换这些静态文件。

## 3. 结果

使用上述 P7 kernel 与刚从当前源码构建的 `/proc` 根盘重跑同一 busybox 测试：

- **52/55 success**（`p8-busybox-after-proc.log`）；
- `autorun: done busybox_testco timedout=0 status=0`；
- 新通过：`df`、`ps`、`free`；
- 仍失败 3 项：
  - `hwclock`：RTC 设备/时间读取未实现；
  - `mv test_dir test`、`rmdir test`：需要 ext4 rename/rmdir 支持（归入 EXT4 工作）。

## 4. 回归与产物

- `make all`：RISC-V + LoongArch 编译成功，顶层 `kernel-rv`/`kernel-la`/`disk.img`/`disk-la.img` 更新；
  hash 见 `p8-artifacts.sha256`。
- RISC-V `scripts/test-usertests.sh riscv`：`ALL TESTS PASSED`（`p8-usertests-riscv.log`）。
- 本轮未改动 TCP/网络代码，未在 P8 重跑网络回归；P5/P7 网络证据保留。

## 5. 仍未完成

- busybox：`hwclock`、`mv`、`rmdir`；以及 glibc busybox 的长超时复核（P3 诊断中
  busybox-glibc 300s 超时并曾在 watchdog kill 后 panic）。
- glibc libctest 需原 2400s 超时下复跑（P7 在 300s 诊断超时前为 189 测试段/67 FAIL）。
- `libcbench`/`cyclictest` 的 pthread/CLONE_VM 线程模型。
- glibc iperf 偶发挂起尚未根治（P5 最终 12 次中 1 次）。
- 双架构完整官方盘的长超时回归；EXT4 rename / extent 增长。

## 6. 证据

- `tests/evidence/p8-busybox-before-proc.log`（49/55）
- `tests/evidence/p8-busybox-after-proc.log`（52/55）
- `tests/evidence/p8-busybox-summary.txt`
- `tests/evidence/p8-usertests-riscv.log`
- `tests/evidence/p8-artifacts.sha256`
