# P2 网络与 SMP 修复（2026-12-21）

本页记录 P1（2026-12-18）之后，`c9a5dc9`、`c80a659`、`2dd46f8` 的修复与最终验证。
P1 中“iperf/netperf 因缺 CLONE_VM/futex 未通过”的结论已被实测推翻；P1 保留作历史记录。

## 1. 最终实测矩阵

环境：QEMU 8.2.2、`-smp 3`；`x0` 挂 Release `pre-20250615` 官方测试盘的裁剪副本
（`snapshot=on`），`x1` 挂本仓库 `disk.img` / `disk-la.img`。完整 4 GB 官方盘仍未回归。

| 测例 | RISC-V | LoongArch |
| --- | --- | --- |
| 官方 basic + lua（musl + glibc） | P1 通过；本轮未重跑静态路径 | 通过（最终内核；0 Assert Fatal、18 lua success、四组 END） |
| `usertests -q` | 通过（最终代码重跑，`ALL TESTS PASSED`） | 未跑 |
| iperf musl（6 项） | 6/6 success；连续 4 次都通过 | 6/6 success |
| iperf glibc（6 项） | 6/6 success（第 2–4 次）；第 1 次在 PARALLEL_UDP 超时，4 次中 1 次 | 6/6 success |
| netperf glibc（5 项） | 5/5 success | 5/5 success |
| netperf musl（5 项） | 5/5 success | 5/5 success |
| `make all` 产物 smoke（musl netperf） | `kernel-rv` + `disk.img` 5/5 | `kernel-la` + `disk-la.img` 5/5 |
| 完整官方测试盘 | 未回归 | 未回归 |

**尚未根治的偶发问题**：RISC-V glibc iperf 共跑 4 次，1 次在 BASIC_TCP 之后的
PARALLEL_UDP 阶段超过 180 s 被 timeout 杀掉。其余 3 次均 6/6。证据中保留了失败日志。

## 2. 修复内容

### 2.1 RISC-V 动态程序（`c9a5dc9`）

- 修复 glibc 动态程序匿名 `MAP_FIXED` mmap：不再忽略请求地址，映射页按请求地址清零
  并返回该地址。此前 glibc 的 BSS/退出列表（`__quick_exit_funcs`）残留文件内容，
  退出时在 `__cxa_finalize` 崩溃。
- 内核提供用户信号返回 trampoline（`0x3f00000000`），不再依赖 glibc 不存在的
  `sa_restorer`；SIGALRM 返回路径恢复。
- 这些修复使官方 musl/glibc netperf 与 iperf 不再需要 `CLONE_VM`/futex 才能跑完。

### 2.2 LoongArch 动态程序与 fork（`c80a659`）

- LoongArch 信号 trampoline `0x700000000000`：懒映射、使用 `li.w a7,139; syscall 0`
  返回，`proc_freepagetable` 清理。
- 修复 fork 解释器映射重复复制：`uvmcopy` 已覆盖 `[0,p->sz)` 内的映射，
  `kfork_stack` 只补拷超出 `PGROUNDUP(p->sz)` 的部分，避免 `mappages: remap` 与
  netserver fork 崩溃。
- `trap.c` 的 LA 用户态 trap 返回路径调用 `sigdeliver()`，定时器中断调用
  `check_alarms()`。

### 2.3 TCP 末段/FIN 顺序与接收截断（`2dd46f8`）

- `tcp_close()` 在还有未 ACK 的数据段时不立即发送 FIN，记录 `fin_pending`；
  等 `tcp_ack_all()` 收到最后一个数据段的 ACK 后再发 FIN。避免 FIN 覆盖 pending
  数据段的重传记录，导致 iperf3 最终控制消息丢失、对端提前 EOF。
- FIN 只有在序号正好落在当前 `rcv_nxt` 时才被接受；超前的 FIN（前面数据尚未到齐）
  只回 ACK，不进入 CLOSE_WAIT。这修复了“control socket has closed unexpectedly”。
- 接收缓冲不足时拒绝整个数据段且不推进 `rcv_nxt`，让发送方重传；不再截断后仍按
  `datalen` 推进并回 ACK（旧代码会永久丢失尾部数据）。
- `ip.c` 环回队列从 16 扩到 128 格，覆盖 `-P 5` 并行连接的突发，降低队列满时静默
  丢包的几率。

### 2.4 LoongArch 各 hart 异常入口（`2dd46f8`）

- 根因：`trapinit()` 只在 boot hart 执行，`trapinithart()` 只设置 EUEN；次 hart 的
  TLBRENTRY/EENTRY/MERRENTRY 仍为 0。某次 proc[0] 被调度到次 hart，在 `forkret`
  首次访问高地址内核栈时发生 TLB refill，入口跳到 0，同时仍持有 `proc[0].lock`，
  其余 hart 在 `acquire` 自旋，系统完全卡死。
- 修复：在 `trapinithart()` 给每个 hart 设置
  `EENTRY=kernelvec`、`TLBRENTRY=handle_tlbr`、`MERRENTRY=handle_merr`。
- QEMU monitor 抓到的挂死实例显示 CPU2 `PC=0`、`TLBRENTRY=0`、
  `TLBRBADV=0x7fffffffdff8`（forkret 保存 RA 的栈地址），CPU0/1 都在 `acquire`
  等待 `proc[0].lock`；分析见 `tests/evidence/p2-la-tlbrentry-hang-analysis.txt`。
- 修复后连续 40 次启动均在 0.4–0.8 s 内到达 `init: mounted ext4`；随后最终矩阵全部通过。

## 3. 已知限制（如实）

1. RISC-V glibc iperf 仍有偶发 PARALLEL_UDP 超时（4 次中 1 次）；其余已测网络组通过。
2. TCP 仍是 4 KiB 接收缓冲 + 停等发送。接收缓冲满时拒绝整段并等重传，流控/窗口更新
   尚未实现，iperf 的吞吐数字很低；官方脚本只检查退出码与 success 标记。
3. LoongArch 的 ECFG/TCFG 定时器配置仍只在 boot hart 的 `trapinit()` 中进行；
   本轮修复了每个 hart 的异常入口，但未改变次 hart 不接收定时器中断的既有 SMP 策略。
4. 完整官方 4 GB 测试盘尚未全量回归；P1 记载的 busybox 47/55、EXT4 rename/大文件
   indirect 等限制仍在。

## 4. 证据

最终提交为 `2dd46f8`（其前有 `c80a659`、`c9a5dc9`）；测试用代码与该提交一致。

- `tests/evidence/p2-final-results-20261221.txt`（矩阵与限制汇总）
- `tests/evidence/p2-rv-iperf-musl.log`、`p2-rv-iperf-musl-run2.log`、
  `p2-rv-iperf-musl-run3.log`、`p2-rv-iperf-musl-run4.log`（4 次均 6/6）
- `tests/evidence/p2-rv-iperf-glibc.log`（第 2 次）、`p2-rv-iperf-glibc-run3.log`、
  `p2-rv-iperf-glibc-run4.log`（第 3–4 次）、`p2-rv-iperf-glibc-timeout-flake.log`（第 1 次超时）
- `tests/evidence/p2-rv-netperf-glibc.log`、`p2-rv-netperf-musl.log`
- `tests/evidence/p2-rv-usertests.log`
- `tests/evidence/p2-la-basic-lua.log`
- `tests/evidence/p2-la-iperf-glibc.log`、`p2-la-iperf-musl.log`
- `tests/evidence/p2-la-netperf-glibc.log`、`p2-la-netperf-musl.log`
- `tests/evidence/p2-la-boot-stress-40.txt`
- `tests/evidence/p2-la-tlbrentry-hang-analysis.txt`、`p2-la-tlbrentry-hang-monitor-raw.txt`
- `tests/evidence/p2-make-all-20261221.txt`、`p2-final-artifacts.sha256`
- `tests/evidence/p2-final-rv-netperf-smoke.log`、`p2-final-la-netperf-smoke.log`

更早的 P0/P1 记录和证据索引见 [P1-官方测例进展.md](P1-官方测例进展.md) 与
`tests/evidence/README.md`。
