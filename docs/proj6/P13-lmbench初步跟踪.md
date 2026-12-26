# P13 — lmbench 初步跟踪：init_timing 循环与两个试修方向（2026-12-26）

## 1. 跟踪

在临时 worktree（`04103fd`，之后已删除，主仓库未改）里给 `sys_linux()` 加了临时
`printf`：只记录 `p->name` 以 `lmb` 开头的 Linux 进程的系统调用（前 400 次）。
用只含 `/musl/lmbench_testcode.sh` 的官方裁剪盘，在官方 RISC-V QEMU 布局下运行。

原始 trace（`tests/evidence/p13-lmbench-syscall-trace.log`）的第一条是
`set_tid_address`，随后不断重复：

- `165` = `getrusage(RUSAGE_SELF, …)`：缓冲区 `0xc9140` / `0xc9270`；
- `113` = `clock_gettime` 两次（musl 的 `gettimeofday` 包装）。

没有 `linux: unimplemented syscall` 输出；user PC 0x97420（getrusage 返回点）与
0xa397c（`__clock_gettime`）也证明不是缺系统调用。

反汇编官方 `lmbench_all`（ELF 带 debug_info，从官方盘 dump）后确认：

- `getrusage` 的调用点属于 `start()`/`stop()`；
- 外层是 `benchmp_interval()` → `init_timing()` → `compute_enough()` →
  `find_N()` / `time_N()` / `duration()` 的校准循环；
- `duration(N)` 反复 `start(); enough_duration(N); stop();`，故看到上述四连
  syscall；`benchmp_interval` 的校准若 `result` 不在 `enough` 的 0.99–1.2 区间，
  会把 `iterations` 左移 3 位，直到 >1<<27 才退出校准。

## 2. 试过的两个方向（均未解决）

1. **getrusage 全零**：临时让 `getrusage` 返回随 ticks 增长的 `ru_utime`（也试过
   同时填 `ru_stime`），90 秒内仍无首条 `lat_syscall` 输出。
2. **时钟只有 10 Hz 粒度**：临时把 RISC-V 的 `clock_gettime`/`gettimeofday` 改为
   直接读 `r_time()`（QEMU virt 10 MHz 计数）的微秒/纳秒分辨率；构建成功，
   lmbench 仍跑到外层 600s 超时只有 `latency measurements`（没有输出）。
   `tests/evidence/p13-lmbench-highres-clock.log`。
   两个方向没有同时叠加测试；高分辨率补丁没有提交，主仓库未改。

## 3. 下一步建议

- 用 `addr2line`/源码版 `lib_timing.c` 对照，或加临时的 `timespent()`/`get_n()`/
  `enough` 返回值打印，确认到底卡在 `compute_enough` 还是 `benchmp_interval` 的
  校准/信号阶段；可先用环境变量 `ENOUGH=5000 TIMING_O=… LOOP_O=…` 旁路校准做对照
  （未试）。
- 这条线的目标是解除完整官方盘 H1 的 `lmbench-musl` 阻塞；在解决前不要声称
  完整盘通过。
