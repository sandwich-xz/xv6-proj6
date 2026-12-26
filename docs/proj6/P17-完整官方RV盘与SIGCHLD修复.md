# P17 完整官方 RV 盘走完全部 24 组：SIGCHLD/rt_sigsuspend 修复（2026-12-26）

> 日期：2026-12-26。范围：H1/H7。日志与摘要见 `tests/evidence/p17-*`；官方盘 `snapshot=on`，未修改。

## 1. 结论

- **2026-12-26 RV 完整官方 4GB 盘（musl + glibc，原 autorun 超时）首次走完全部 24 个组**：
  - `groups_started: 24`，其中 **22 组正常打印 `OS COMP TEST GROUP END` 并 `autorun: done ... timedout=0`**；
  - `ltp-musl`、`ltp-glibc` 在 300 s 组超时内未打印 END（`autorun: ... timedout=1`）；
  - `autorun: all test scripts finished`，QEMU 正常结束；**无 panic、无 watchdog**。
- 这证明 lmbench 阻塞已经解除，完整盘能够继续通过 unixbench、iozone、glibc 全套组（这些组在 P9/P16 时尚未到达）。
- 该构建（p17b）的 `netperf-musl`/`netperf-glibc` 均 1/5，原因是本轮 SIGCHLD 改动让 netserver 的 select 返回 EINTR；随后源码已修复（select/ppoll 不再被 pending SIGCHLD 打断），裁剪盘 netperf 两 libc 复测 **10/10**（重试；第一次 9/10，有一个 glibc UDP_STREAM 抖动）。完整 LA 盘尚未回归。

## 2. p17b 全盘各组结果

| 组 | musl | glibc |
| --- | --- | --- |
| basic | END | END |
| busybox | **55/55 success** | **55/55 success** |
| lua | **9/9 success** | **9/9 success** |
| libctest | END；**184 Pass**（其余 FAIL，pthread/futex 类为主） | END；**144 Pass**（其余 FAIL） |
| libcbench | END；日志有 usertrap | END；日志有 usertrap |
| iperf | **6/6 success** | **6/6 success** |
| netperf | 1/5（此构建的 SIGCHLD 回归） | 1/5（同） |
| cyclictest | 0/4 | 0/4 |
| lmbench | **END** | **END** |
| unixbench | **END** | **END** |
| iozone | **END** | **END** |
| ltp | 300 s 超时，无 END | 300 s 超时，无 END |

## 3. 本轮源码修复

1. **`rt_sigsuspend`（syscall 133）**：此前未实现。busybox 的 `wait` 内建在 `wait4(WNOHANG)` 后调用 `sigsuspend` 等待 SIGCHLD；ENOSYS 使 `wait` 忙循环，`looper`/`multi.sh` 把 unixbench 卡到 1800 s 超时，并产生海量 `unimplemented syscall 133`。现在等待任意 pending 信号，返回 `-EINTR`。
2. **SIGCHLD 投递**：
   - `struct proc` 增加 `sigchld_handler/sigchld_restorer`，pending 增加 bit 2；
   - `kexit()` 给父进程置 SIGCHLD pending 并唤醒；
   - `rt_sigaction` 支持 signum 17，`sigdeliver` 支持 bit 2，`ksignal` 支持 `kill(pid, SIGCHLD)`；
   - fork/allocproc 初始化/复制字段。
3. **select/poll 的 SIGCHLD 屏蔽**：`pselect6`/`ppoll` 仅在 SIGALRM/SIGUSR1 pending（bits 0/1）时返回 EINTR；SIGCHLD pending 不再打断 netserver 的 select（修复本轮引入的 netperf 回归）。
4. **补齐小系统调用**：`sync`(81) 成功、`fchownat`(54) 接受（root 测试环境）、`membarrier`(283) 成功。
5. **`/bin/true`、`/bin/false`**：新增 `bintrue.c`/`binfalse.c` 并接入 UPROGS；init 建立 `/bin/true`、`/bin/false` 硬链接。

## 4. 验证

- 裁剪盘 `unixbench-musl` 修复后 `OS COMP TEST GROUP END`、`autorun: done unixbench_test timedout=0 status=0`；`looper/multi.sh` 不再卡死（`p17-rv-unixbench-trimmed.log`）。
- 裁剪盘 `netperf` 两 libc：修复 select 后第一次 9/10（glibc UDP_STREAM 一次 `recv_response_timed_n` 抖动），重试 **10/10**（`p17-rv-netperf-*.log`）。
- 自定义 `busybox wait` 测试：`WAIT_DONE=0`、`WAIT_DONE2=0`（`p17-rv-sigchld-wait.log`）。
- 全盘 p17b 日志：`p17-rv-full-before-select-fix.log`（2.7 MB），摘要 `p17-rv-full-before-select-fix.summary.txt`。

## 5. 剩余

- p17b 全盘日志中仍见的未实现系统调用：`futex` 98（约 61k 次）、`fchmodat` 53（58 次）、`shmget` 194（14 次）、`semtimedop` 216（8 次）、`get_robust_list` 100（2 次）；这些属于 H5 线程/IPC 与 LTP 收敛范围。
- LTP 组在 300 s 内只跑到 `asapi_01`，未打印 END；未调整超时或跳过测试。
- unixbench 组已 END，但 `SPAWN`/`EXECL`/`SHELL1`/`EXEC` 等子项没有数值输出（官方盘缺 `sort.src`、部分执行失败等），不能当作 unixbench 全项分数。
- 全盘日志有 38 行 `usertrap()/unexpected`（无 panic；libcbench/信号相关，未逐项归类）。
- **完整 LoongArch 官方盘尚未回归**。
