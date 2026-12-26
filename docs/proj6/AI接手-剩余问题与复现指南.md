# proj6 AI 接手说明 — 剩余问题、证据与复现（2026-12-21，2026-12-26 更新）

> **2026-12-26 更新**：本文其余部分保留 2026-12-21 的接手背景；当前事实以本条与 P16 为准：
> - busybox musl/glibc 双架构（RV/LA）均 **55/55**；lmbench-musl 双架构裁剪官方盘整组跑完（`group END`、`timedout=0`），见 [P16-lmbench与glibc-busybox.md](P16-lmbench与glibc-busybox.md)。
> - RISC-V `usertests -q` 回归 `ALL TESTS PASSED`；RISC-V iperf 3/3 回归通过。
> - 仍未做：完整官方整盘（lmbench 之后的组）重跑、H5 线程/IO 模型、H6 extent 增长、H7 unixbench/iozone/ltp/glibc 全组。
> - 当前开发路径：WSL 内 `/root/oscomp/proj6`，工具/临时盘 `/root/oscomp/tools`；QEMU 仍一时刻一个、官方盘一律 `snapshot=on`。

**先读这份文档。** 它面向接手工作的同学/AI，说明当前仓库状态、尚未解决的问题、
证据在哪、以及如何在本机复现。历史细节可继续读 `README.md` 与
`docs/proj6/P2…P8` 文档；本文是当前状态入口。

## 0. 当前快照

- 仓库：VM 上 `/home/s4ndw1ch/oscomp/proj6`（GitLab:
  `https://gitlab.eduxiji.net/T2026900029913118/project3328599-425751.git`，
  GitHub: `https://github.com/sandwich-xz/xv6-proj6.git`）。
- 最近功能提交：**`8edd29b`（P8）**；`main` 与 `master` 均已推送到 GitHub 和 GitLab
  （最后一次 push 输出成功）。本交接文档提交只增加文档/证据，不改功能代码。
- 工作树：功能源码 clean；顶层产物由 P8 源码 `make all` 生成。
- 官方盘（VM 上，**不要覆盖/修改**，QEMU 一律 `snapshot=on`）：
  - RISC-V `/home/s4ndw1ch/oscomp/tools/sdcard-rv.img`（sha256 前缀 `95973543…`）
  - LoongArch `/home/s4ndw1ch/oscomp/tools/sdcard-la.img`（`1aa79d03…`）
  - 详细 hash：`tests/evidence/p3-official-disks.sha256`。
- 当前没有应由接手者继续等待的后台 QEMU；最后一次长超时 libctest 试验已按用户要求
  停止，阶段性日志保存在 `tests/evidence/p9-libctest-long-partial.log`
  （109 test END / 39 FAIL，无 panic，未跑完）。

## 1. 状态速览

| 项目 | 当前状态 | 证据 |
| --- | --- | --- |
| `make all`（RV+LA） | 通过 | `p8-artifacts.sha256` |
| RISC-V `usertests -q` | **ALL TESTS PASSED** | `p8-usertests-riscv.log` |
| RISC-V musl busybox | **55/55**（2026-12-26，P16；glibc 同） | P16、`p16-rv-musl-busybox.log` |
| RISC-V glibc iperf | **已根治（P11）**：根因是用户 FPU 寄存器未保存/恢复；修复后 30/30 + 复测 30/30 | P11 文档、`p11-rv-glibc-iperf-fp-summary.txt` |
| LoongArch glibc iperf | 最终产物 6/6 success（38s） | `p7-la-glibc-iperf.log` |
| libctest-musl | 217 test END / 39 FAIL；组结束 timedout=0 | P6 文档、`p6-rv-libctest-sigwait.log.gz` |
| libctest-glibc | 已修掉 fscanf `panic ilock`；300s 短超时下 189 END/67 FAIL 未完成；更长试验 stopped at 109 END/39 FAIL | P7 文档、`p9-libctest-long-partial.log` |
| libcbench / cyclictest | 仍缺 pthread 线程模型等；未通过 | P3/P4 文档、失败日志 |
| unixbench / lmbench / iozone / ltp | lmbench-musl 裁剪盘已整组跑完（P16）；unixbench/iozone/ltp 仍未全通过 | P16、P3/P4 文档及日志 |
| 双架构完整 4GB 盘正式长超时回归 | **尚未做**（P3/P4 只是诊断普查，短超时 + watchdog kill 会污染后续组） | P3/P4 文档 |
| EXT4 rename/rmdir、extent 增长 | **尚未实现**（仓库里没有 rename syscall） | `src/kernel/ext4.c`、P2/P3 |

## 2. 构建、运行与硬注意事项

```sh
cd /home/s4ndw1ch/oscomp/proj6
# 清理切换 ARCH（源码在 RV/LA 间切换必须 clean；make all 会自行处理）
make all
# 校验顶层产物（如果与 P8 相同；之后改动则更新 hash 文件）
sha256sum -c tests/evidence/p8-artifacts.sha256

# RISC-V 回归
make -C src clean
bash scripts/test-usertests.sh riscv
```

官方布局的 RISC-V QEMU（与评测一致；短超时只是诊断，不要充当正式结果）：

```sh
timeout 3600 qemu-system-riscv64 -machine virt -bios default -kernel kernel-rv -m 128M -smp 3 -nographic \
 -drive file=/home/s4ndw1ch/oscomp/tools/sdcard-rv.img,if=none,format=raw,id=x0,snapshot=on \
 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0 -no-reboot \
 -device virtio-net-device,netdev=net -netdev user,id=net -rtc base=utc \
 -drive file=disk.img,if=none,format=raw,id=x1,snapshot=on \
 -device virtio-blk-device,drive=x1,bus=virtio-mmio-bus.1 < /dev/null > /tmp/run-rv.log 2>&1
```

LoongArch 官方布局：

```sh
timeout 3600 qemu-system-loongarch64 -kernel kernel-la -m 1G -smp 3 -nographic -no-reboot \
 -drive file=/home/s4ndw1ch/oscomp/tools/sdcard-la.img,if=none,format=raw,id=x0,snapshot=on \
 -device virtio-blk-pci,drive=x0,disable-legacy=on,vectors=0 \
 -device virtio-net-pci,netdev=net0,disable-legacy=on -netdev user,id=net0 -rtc base=utc \
 -drive file=disk-la.img,if=none,format=raw,id=x1,snapshot=on \
 -device virtio-blk-pci,drive=x1,disable-legacy=on,vectors=0 < /dev/null > /tmp/run-la.log 2>&1
```

硬注意事项：

- **不要只信组的退出码/`status=0`**：autorun 的组结束 status 常常是 shell 的退出码，
  内层测试可能 fail/timeout。必须看 `OS COMP TEST GROUP START/END`、
  `autorun: ... timedout=...` 和组内 `success`/`FAIL`/`success ======` 标记。
- P3/P4 的“全盘诊断普查”用了缩短的分组超时，且 watchdog `kill` 后会遗留子进程并可能
  触发 panic（`ilock`/`iunlock`）；后段结果会被污染。**正式回归必须用原超时和全新
  QEMU boot，且同一时间只跑一个 QEMU。**
- `kernel-rv`/`kernel-la`/`disk.img`/`disk-la.img` 是 `make all` 生成的顶层产物；
  改代码后要重新 `make all`，否则会测到旧二进制。
- `/tmp/*.img` 中的裁剪盘是临时文件，可能被清理；需要时按下文重建。
- 现有 `docs/proj6/交接说明.md` 等旧文档是历史快照；以本文件 + P2…P8 最新状态为准。

## 3. 未完成问题清单（按优先级）

### H1【最高】原超时下双架构完整 4GB 盘正式回归

现在还没有一份“原超时、无污染”的完整官方盘通过记录。P3/P4 只是诊断普查：
RISC-V musl 已逐组跑过（basic/lua/iperf/netperf 等通过，已知 libctest/libcbench/
cyclictest/iozone/ltp/lmbench/unixbench 失败）；RISC-V glibc 只到前段；
LoongArch 只做了更短的诊断普查。

下一步：

1. 用最新 `make all` 后的顶层 `kernel-rv`/`disk.img`，按上面命令跑完整官方 RV 盘，
   保留原始 autorun 超时（不要改超时），fresh boot。
2. 跑完整官方 LA 盘（`kernel-la`/`disk-la.img`）。
3. 把日志保存到 `tests/evidence/`，更新 `README.md`、新增 P9/P10 文档并 commit/push。
4. 已知可能阻塞：`lmbench` 停在 `latency measurements`；`unixbench` 曾 `panic: ilock`
   （P7 的 `f->ip` stale 修复可能相关，但**尚未复跑确认**）；`iozone` 缺 SysV shm；
   `ltp` 超时；busybox-glibc 长超时/杀进程后状态未复核；`libctest-glibc` 见 H2。

### H2 glibc libctest 完成与结果归档

- P7 已修复 `fstat` on pipe 导致 stale `f->ip` panic；之后 glibc libctest 在 300s
  诊断根盘上跑到 **189 test END / 67 FAIL** 后看门狗超时（未完成）。
- 之后用 1200s 超时根盘`/tmp/g15-p9-libctest-long-disk.img`做长试验，在 109 END /
  39 FAIL 时按用户要求停止（无 panic）；日志 `p9-libctest-long-partial.log`。
- 复现（当前 `/tmp/g15-iperf-disk.img` 实际只含 `/glibc/libctest_testcode.sh`；
  名字是历史遗留，勿按名字误用）：

```sh
# 用原始 autorun（libctest 2400s 超时）的顶层 root：
timeout 3600 qemu-system-riscv64 -machine virt -bios default -kernel kernel-rv -m 128M -smp 3 -nographic \
 -drive file=/tmp/g15-iperf-disk.img,if=none,format=raw,id=x0,snapshot=on \
 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0 -no-reboot \
 -device virtio-net-device,netdev=net -netdev user,id=net -rtc base=utc \
 -drive file=disk.img,if=none,format=raw,id=x1,snapshot=on \
 -device virtio-blk-device,drive=x1,bus=virtio-mmio-bus.1 < /dev/null > /tmp/libctest-glibc.log 2>&1
```

目标/验收：组 `autorun: done libctest_testc timedout=0`；记录 END/FAIL 数、
按类别整理失败（pthread/sem/TLS 需线程模型，utime/statvfs/lseek_large 等是单独语义）。
若成功，最好用当前顶层 root 再跑一遍 libctest-musl（P6 的 217/39 是 P7/P8 前的结果）。

### H3 RISC-V glibc iperf 偶发 PARALLEL_UDP/若干阶段挂起（已解决，见 P11）

> 2026-12-24 更新：根因已找到并修复——内核未保存/恢复用户 FPU 寄存器，
> iperf3 的 double 运算被抢占污染，统计定时器 usecs=0 造成 malloc 风暴耗尽内存。
> 修复后 RISC-V iperf 30/30（再复测 30/30），LoongArch 19/20（另 1 次为启动早期
> 卡死）。详见 `docs/proj6/P11-用户浮点寄存器上下文缺失是iperf挂起根因.md`。
> 以下为历史记录。

P5 修复了真实 TCP bug（重传 payload 从未复制到 `t->tx`、`TCP_ACCEPTQ 4→16` 且
满队丢 SYN、`REXMIT_TICKS 30→10`、`tcp_timer` 加 tcb 锁、`tcp_alloc` 原子 claim）。
失败率从基线 4/5 通过到最终配置 11/12 通过，但**偶发挂起仍未消除**：最后失败为
`REVERSE_TCP begin`，90s 被外层 timeout 杀掉。P2 已知 TCP 没有真正的窗口更新/流控，
4 KiB 接收缓冲满时只拒绝整段等重传；这可能是剩余长尾之一。

复现方法（需自己重建仅 glibc iperf 的裁剪盘）：

```sh
cp --sparse=always /home/s4ndw1ch/oscomp/tools/sdcard-rv.img /tmp/iperf-trial.img
for n in unixbench busybox cyclictest netperf lmbench iperf libcbench libctest ltp iozone lua basic; do
  debugfs -w -R "rm /musl/${n}_testcode.sh" /tmp/iperf-trial.img >/dev/null 2>&1 || true
done
for n in unixbench libcbench libctest busybox cyclictest netperf lmbench ltp iozone lua basic; do
  debugfs -w -R "rm /glibc/${n}_testcode.sh" /tmp/iperf-trial.img >/dev/null 2>&1 || true
done
# 保留 /glibc/iperf_testcode.sh（官方原脚本）；用顶层 kernel-rv + disk.img 跑，
# 每次外层 timeout 90，成功判据：六条 end: success 且 autorun done ... timedout=0。
# 完整试验日志与阶段统计：tests/evidence/p5-rv-glibc-iperf-trials.tar.gz
# 汇总：tests/evidence/p5-tcp-trial-summary.txt
```

### H4 busybox 剩余项与 glibc busybox

- 2026-12-26 更新：musl 与 glibc busybox 双架构均为 **55/55**（RTC、rename/rmdir、statfs/sysinfo 修复后），见 P16。
- （历史 2026-12-21 状态）musl busybox 52/55；剩余 hwclock/mv/rmdir。
- 复现：`/tmp/sdcard-busybox.img`（目前只有 musl 的 busybox/lua/basic 脚本）当 x0 +
  顶层 `disk.img` 当 x1；约 141s 跑完。成功/失败看 `testcase busybox ... success/fail`。
- P8 的 `/proc/mounts`、`/proc/meminfo`、`/proc/swaps`、`/proc/uptime` 是**静态文件**；
  真实的进程/内存 procfs 未实现，后续可替换。
- glibc busybox 需要长超时复跑；P3 短超时 300s 曾卡在 `sort | ./busybox uniq`
  并在 watchdog kill 后出现 `panic: iunlock`，P7 的 stale f->ip 修复后未复核。

### H5 libcbench / cyclictest 的 pthread 与 IPC

- 需要真正的线程模型：`clone(CLONE_VM)`（目前 `sys_linux L_clone` 直接返回 -1）、
  futex（syscall 98 `unimplemented`）、TLS、pthread 语义。`libcbench` 的
  `b_pthread_createjoin_serial1/2` 曾触发 trap；`cyclictest` 最终报
  `FATAL: failed to create thread 0: Resource temporarily unavailable`。
- `cyclictest` 还需要处理 `shm_unlink`、hackbench 的 `Creating fdpair`（`socketpair`
  目前未实现）和 stress 部分；部分请求可用 stub 减少噪声，但 pthread 是硬阻塞。
- `libcbench` / cyclictest 的失败日志在 P3/P4 文档及 `tests/evidence/p3-*`。

### H6 EXT4 rename/rmdir 与 extent 增长

- 全仓库没有 `rename`/`renameat` 系统调用（`grep` 无结果）；`ext4.c` 目前有 extent
  读取/释放（`e4_free_extent_root` 等）但没有 extent 增长/插入。这就是 busybox
  `mv`/`rmdir` 失败和 EXT4 大文件/增长项的原因。
- 要做：VFS/inode_ops 的 rename/unlink 目录支持、Linux `renameat`/`renameat2`、
  ext4 目录项移动/目录 nlink 调整、extent 树增长；先在官方 ext4 盘（挂 `/mnt`）
  用 busybox `mv`/`rmdir` 与大文件回归，切勿改官方原盘（`snapshot=on`）。
- 相关背景：P2 记载 EXT4 新建文件受 single-indirect 约 4 MiB 限制，extent 增长尚未实现。

### H7 其它官方组

- `lmbench`：2026-12-26 已修复并整组跑完（裁剪盘，P16）；完整盘后续组待重跑；
  `unixbench`：曾 `panic: ilock`（P7 可能相关但未复跑）；
  `iozone`：缺 SysV shm（`shmget` 194 等）大量失败；`ltp`：超时与大量 FAIL；
  `busybox-glibc` 未知；`libcbench`/`cyclictest` 见 H5。
- 详细 P3/P4 表格和原始日志均在仓库证据中。

## 4. VM `/tmp` 现成临时产物（可能被清理）

| 路径 | 内容/用途 |
| --- | --- |
| `/tmp/g15-p9-libctest-long-disk.img` | 当前源码 P8 init + libctest 1200s 超时的根盘；用顶层 `kernel-rv` 当 x1、`/tmp/g15-iperf-disk.img` 当 x0 |
| `/tmp/g15-iperf-disk.img` | **现在是 glibc libctest 专用**裁剪盘（只留 `/glibc/libctest_testcode.sh`）；名字是历史遗留 |
| `/tmp/sdcard-busybox.img` | musl busybox/lua/basic 脚本（busybox 52/55 测试盘；P8 版） |
| `/tmp/sdcard-la-quick.img` | 目前只保留 `/glibc/iperf_testcode.sh`，用于 LoongArch glibc iperf 回归 |
| `/tmp/g15-la-survey-disk.img`/`/tmp/g15-la-survey-kernel` | P4 LoongArch 短超时诊断根盘/内核（历史；不建议正式回归） |
| `/tmp/g15-survey2-disk.img`、`/tmp/g15-survey-disk.img` | P3 的短超时 RISC-V 诊断根盘（历史；已被污染，不建议据此判正式失败） |

旧临时盘即使找不到，也可按 P3/P4 文档或上文 H3 的命令重建；正式测试直接用官方盘 +
顶层产物。

## 5. 证据索引（仓库内）

- 构建/回归：`tests/evidence/p3-artifacts.sha256` … `p8-artifacts.sha256`、
  `p8-usertests-riscv.log`、`p7-la-glibc-iperf.log`。
- P3 完整盘诊断：`docs/proj6/P3-完整盘普查与脚本兼容修复.md`、`p3-rv-full-partial.log`、
  `p3-rv-survey2.log`。
- P4 LoongArch 诊断 + ENOENT 修复：`docs/proj6/P4-LoongArch普查与execve-ENOENT修复.md`、
  `p4-la-survey.log`。
- P5 TCP 与 iperf 抖动：`docs/proj6/P5-TCP重传并发修复与iperf抖动.md`、
  `p5-tcp-trial-summary.txt`、`p5-rv-glibc-iperf-trials.tar.gz`。
- P6 libctest SIGCHLD：`docs/proj6/P6-libctest-SIGCHLD等待与结果.md`、
  `p6-rv-libctest-sigwait.log.gz`、`p6-libctest-summary.txt`。
- P7 ilock 根因：`docs/proj6/P7-libctest-panic-ilock根因与文件描述符ip修复.md`、
  `p7-ilock-*`、`p7-rv-glibc-libctest.log`。
- P8 busybox：`docs/proj6/P8-busybox-52of55-静态proc.md`、`p8-busybox-*.log`。
- 用户停止时的 P9 长试验：`p9-libctest-long-partial.log`（未完成）。

## 6. 给接手 AI 的启动提示词

> 你在 `/home/s4ndw1ch/oscomp/proj6` 接手 xv6 proj6。先读 `README.md`、
> `docs/proj6/AI接手-剩余问题与复现指南.md`、P2–P8 文档；不要修改官方盘，QEMU 一律
> `snapshot=on`，同一时间只跑一个 QEMU，切换架构前 `make -C src clean`。
> 当前最新功能提交 `8edd29b`（P8）：RV usertests 通过、musl busybox 52/55、
> libctest-glibc 已无 fscanf panic 但未完成、glibc iperf 仍偶发挂起。
> 请优先做 H1（原超时完整官方盘双架构回归）和 H2（glibc libctest 在原始 2400s
> 超时下跑完并记录）；再按 H3–H7 继续。每次结果放 `tests/evidence/`、更新文档、
> commit 并推送 GitLab/GitHub 的 main 与 master。报告时不要宣称未验证的通过项。
