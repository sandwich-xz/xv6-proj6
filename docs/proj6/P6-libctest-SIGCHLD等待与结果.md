# P6 — libctest 的 SIGCHLD/rt_sigtimedwait 最小支持与结果（2026-12-21）

本页记录 P5（`6ab78a3`）之后对 `src/kernel/syslinux.c` 的最小
`rt_sigtimedwait(SIGCHLD)` 支持，以及 RISC-V 官方测试盘上 libctest 的真实结果。
**libctest 仍没有通过**，但已经从“所有用例在 harness 立即失败”推进到
“musl 组完成运行，多数用例不再因 harness 退出，glibc 组因内核 panic 未完成”。

## 1. 背景

P3/P4 后 libctest 已能通过脚本执行阶段，但 `runtest.exe` 每个用例都报：

```
src/common/runtest.c:82: <name> sigtimedwait failed: Operation not permitted
FAIL <name> [unknown]
```

musl libc-test 的 `runtest.c` 逻辑是：fork/exec 测试子进程，安装并屏蔽 SIGCHLD，
调用 `sigtimedwait(SIGCHLD, NULL, {5s})`，然后 `waitpid` 取得真实退出状态；
`sigtimedwait` 是 harness 的等待机制，不是可忽略的普通测例。

## 2. 实现（`src/kernel/syslinux.c`）

- 新增 syscall 137 分支（generic Linux `rt_sigtimedwait`）：
  - 读取 mask 的前 8 字节；仅当 mask 为空或包含 SIGCHLD（bit 16）时查询子进程。
  - 读取 timeout timespec（秒/纳秒 → 10Hz ticks）。
  - 循环：
    - 调用新 helper `l_zombie_child(p)`：扫描 `proc[]`，在 `q->lock` 下检查
      `q->parent == p && q->state == ZOMBIE`，**不 reap** 任何子进程。
    - 找到 zombie：若调用者给了 siginfo 指针，写入 128 字节 siginfo（si_signo=17,
      si_code=1）；返回 `17`（SIGCHLD）。
    - 超时：返回 `-11`（-EAGAIN）。
    - 否则 `yield()` 让子进程继续；timeout 是 runtest 的 5 秒。
- 这只是 libctest `runtest` 所需的**最小 SIGCHLD 等待**：不实现任意信号处理器、
  sigprocmask 真实阻塞或 SIGCHLD 信号投递。原来的 SIGALRM/SIGINT 路径不变；
  `runtest` 在 sigtimedwait 返回后自行 `waitpid`，因此可以继续比较退出状态。
- 该实现是“poll zombie child + yield”，不是完整 POSIX 信号实现；它足够让 harness
  真实 reap，并避免之前每个用例直接 FAIL [unknown]。后续如做一般信号语义需替换。

## 3. 实际结果（RISC-V 官方 4GB 盘）

测试根盘：P3 时的定时目标根盘（autorun 只允许 `libctest` 与 `cyclictest` 两组）；
x0 为官方 `sdcard-rv.img`，x1 为该根盘，官方 `virt` 布局（`-m 128M -smp 3`）。

- **libctest-musl**：`autorun: done libctest_testc timedout=0 status=0`。
  - 完整日志（gzip）中该组的 test section `END` 计数 **217**，`FAIL` 行 **39**。
  - 失败名包括：`pthread_tsd`、`pthread_cancel`、`pthread_cancel_points`、
    `pthread_cancel_sem_wait`、`pthread_cond`、`pthread_cond_smasher`、
    `pthread_exit_cancel`、`pthread_once_deadlock`、`pthread_robust_detach`、
    `pthread_rwlock_ebusy`、`sem_init`、`tls_init`、`tls_local_exec`、
    `tls_get_new_dtv`、`setjmp`、`utime`、`statvfs`、`rlimit_open_files`、
    `ftello_unflushed_append`、`lseek_large`、`daemon_failure`、
    `syscall_sign_extend`。
  - 其中 pthread_*/sem_init/TLS 类仍受缺少 CLONE_VM 线程及信号语义影响；
    utime/statvfs/rlimit 等是独立系统调用或状态语义缺口。
- **libctest-glibc**：musl 组和 cyclictest-musl 之后开始，运行到 fscanf 时出现
  `panic: ilock`；glibc libctest 没有完成。该 panic 与 RISC-V unixbench 早先的
  `panic: ilock` 类似，说明“经过大量 fork/exec/文件操作后的 inode ref/lock 状态”
  仍有内核 bug；本提交未修复。

因此：从“所有用例因 sigtimedwait 立即失败”推进到“musl 组完整跑完，217 个测试段/
39 FAIL”，这是 libctest 的实质进展，但 **libctest 不算通过**，glibc 组仍需修复
`panic: ilock` 后再回归。

## 4. 回归（`make all` 后的顶层产物）

- `make all`：RISC-V + LoongArch 均成功；hash 见 `p6-artifacts.sha256`。
- RISC-V `usertests -q`：`ALL TESTS PASSED`（`p6-usertests-riscv.log`）。
- LoongArch 官方裁剪盘 glibc iperf（最终顶层 `kernel-la`/`disk-la.img`）：
  6/6 `end: success`，`autorun: done iperf_testcode timedout=0`，38s；
  见 `p6-la-glibc-iperf.log`。说明新 syscall 分支不影响 LA 构建/网络回归。
- P5 的 TCP 修复保留；本轮未重跑 P5 的全部 12 个 glibc iperf trial。

## 5. 证据

- `tests/evidence/p6-libctest-summary.txt`：统计与限制汇总。
- `tests/evidence/p6-rv-libctest-sigwait.log.gz`：完整 3.2MB 串口日志的 gzip。
- `tests/evidence/p6-usertests-riscv.log`、`p6-la-glibc-iperf.log`。
- `tests/evidence/p6-artifacts.sha256`。
