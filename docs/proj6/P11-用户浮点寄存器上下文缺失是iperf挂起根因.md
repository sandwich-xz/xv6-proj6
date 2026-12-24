# P11：用户浮点寄存器上下文缺失是 iperf 挂起的根因

- 日期：2026-12-24
- 关联：H3（RISC-V glibc iperf 偶发挂起，阶段 3）
- 范围：RISC-V glibc iperf（官方裁剪盘），并同步修复 LoongArch

## 结论

根因：**内核不保存/恢复用户态浮点/向量寄存器**。

- RISC-V 的 `usertrap` 只把通用寄存器存进 trapframe，`f0-f31` 与 `fcsr`
  没有任何上下文保存；但 `prepare_return` 已把 `SSTATUS_FS` 打开，允许用户态
  执行浮点指令。
- LoongArch 同样：`usertrapret` 已允许用户 FPU/LSX（`EUEN_FPE|EUEN_SXE`），
  但 `f0-f31`、`fcsr0`、`v0-v31` 未保存。
- 在 `-smp 3` 下，只要发生抢占/调度切换（或另一个 hart 上的进程使用 FPU），
  当前进程保存在浮点寄存器里的运算中间值就会被别的进程覆盖。iperf3 的所有
  时间/速率计算都是 `double`，因此会被随机破坏。

### 挂起链（调试打印证实）

1. 服务端 `test->stats_interval = 1.0`（从用户内存直接读出来是 `0x3ff0000000000000`）。
2. `create_server_timers()` 里 `stats_interval * SEC_TO_US` 经 `double->int64`
   得到的 `usecs` 在抢占窗口内被别的进程浮点寄存器覆盖，变成 **0**
   （偶尔变成 `INT64_MAX`/垃圾）。
3. 于是 stats/reporter 定时器的 `usecs=0`（内存里的 stats_interval 仍是 1.0），
   `tmr_run()` 里 `t->time += t->usecs` 永远不前进，定时器**每次循环都到期**。
4. `tmr_run` -> `server_stats_timer_proc` -> `iperf_stats_callback` 被高频调用；
   每次 `add_to_interval_list()` 对每条流 `malloc` 一个 `iperf_interval_results`
   （测试结束才释放）。约 20 秒内服务端内存 1.2MB -> 124MB，撞满 128MB。
5. `mmap` 失败后服务端卡死：不再读数据连接（接收缓冲 4000/4096 满），也不读
   控制连接（1 字节状态未读）；客户端重传 7 次后放弃。
6. 整个 iperf 测试被外层 `timeout 90` 杀掉（rc=124），表现为任意阶段挂起。

旁证：

- 调试 dump 读到 `Timer.usecs=0`，同一次运行里 `test->stats_interval=1.0`；
  正常 run 是 `usecs=1000000`。
- 用户栈回溯（符号取自 iperf3 自带 DWARF）：
  `tmr_run` -> `server_stats_timer_proc`（尾调用）-> `iperf_stats_callback`
  -> `add_to_interval_list` -> `malloc` -> `_int_malloc` -> `sysmalloc` -> `mmap`。
- 修前 iperf 输出的 interval 时间出现 `0.00-5887450.00 sec`、`nan`、`0.00--nan`
  等被污染的浮点值；修后全部消失。

## 修复

- `struct proc` 每进程新增 `fp[32]`、`fcsr`；LoongArch 再新增 `vs[32][2]`（LSX v0-v31）。
- RISC-V：`usertrap()` 入口 `fpsave(p)`；`prepare_return()` 末尾 `fprestore(p)`。
- LoongArch：`usertrap()` 入口 `fpsave(p)`（f0-f31 + v0-v31 + fcsr0）；
  `usertrapret()` 中 `fprestore(p)`。
- `allocproc()` 清零、`kfork_stack()` 复制父进程、`execve` 后清零。
- 内核自身没有浮点/向量运算，所以只需在 trap 边界保存/恢复；进程中途被切换时
  用户寄存器已经在 `p->fp/p->vs` 里保存好了。

## 验证

裁剪盘：RV `/root/oscomp/tools/trim-rv-glibc-iperf.img`（sha256 `afe52bd1...`）
与 LA `/root/oscomp/tools/trim-la-glibc-iperf.img`（sha256 `8d618a7d...`），
官方盘 `snapshot=on`；判据 = qemu rc=0 + `autorun: done iperf_testcode timedout=0`
+ 6 个 `end: success` 且无 fail。

| 测试 | 修改前 | 修改后 |
| --- | --- | --- |
| RV glibc iperf 30 轮 | 24/30（基线） | **30/30** |
| RV 最终构建复测 | — | **20/20 + 10/10 = 30/30** |
| RV musl libctest 回归 | 217 END / 178 Pass / 39 FAIL | 217 END / 178 Pass / 39 FAIL（无回归，218s，rc=0） |
| LA glibc iperf 20 轮 | 未系统性测 | 19/20（第 1 组 9/10，trial 09 停在启动早期未进入 iperf；第 2 组 10/10） |
| iperf 输出异常（nan / 5887450 sec） | 常见 | 消失 |

说明：

- LA trial 09 的日志停在 `hart 2 starting` 之后、`net: first frame` 之前，
  `init: mounted ext4` 都没有出现，是另一处启动/网络初始化偶发卡死，与 iperf
  阶段无关，本轮未处理。
- iperf 输出里的 `Retr 774909488`、`Cwnd 65.4 GBytes` 之类的巨大值来自
  `getsockopt(TCP_INFO)` 返回未初始化字段（固定垃圾值），不影响退出码/判据，
  本轮未改。
- 之前的发送缓冲加锁（commit `4587f72`，基线 24/30 -> 27/30）保留，是真实的
  SMP 并发修复，但不是挂起根因。

## 证据

- 基线：`tests/evidence/p11-rv-glibc-iperf-baseline.txt`（24/30）与 tar.gz
- 修复后：`tests/evidence/p11-rv-glibc-iperf-fp-summary.txt`（30/30 + 20/20 + 10/10）
- 30 轮日志：`tests/evidence/p11-rv-glibc-iperf-fp-30rounds-logs.tar.gz`
- musl libctest 回归：`tests/evidence/p11-rv-musl-libctest-after-fp.txt`
- LA：`tests/evidence/p11-la-glibc-iperf-fp-summary.txt`（19/20 说明）及两组日志 tar.gz
- 本轮调试用的内核打印（已撤，未入库）：
  `/root/oscomp/logs/h3-timer-debug.patch`、`h3-munmap-and-uscan-debug.patch`
- 产物哈希（2026-12-24）：
  - kernel-rv `4fa59c0d74a8172f99128cc2e448a44f3d97b5531c9e795cb930dcbfaf6bf335`
  - kernel-la `0fa49fa2eceabbdd6114435696ed7d1f55c6e49ea0296793aad14b37b1657667`
  - disk.img `01164d1fcc575ae9616d1df26cf17c5f2040751852b59a3f45f9454ff92fa0b6`
  - disk-la.img `44990a4283da61217d0f9bc9a027e9ea57986f30f20ead0dc2da4d0e5a55fcba`
