# P5 — TCP 重传/并发修复与 RISC-V glibc iperf 抖动复测（2026-12-21）

本页记录 P4（`f82f9de`）之后对 `src/kernel/tcp.c` 的一组正确性修复与
RISC-V glibc iperf 偶发挂起的复现实验。**偶发挂起尚未消除**：最终配置 12 次中仍有
1 次在 90 秒超时，详见第 3 节，不能把本页写成“已根治”。

## 1. 复现方法

- 从官方 `/home/s4ndw1ch/oscomp/tools/sdcard-rv.img` 新复制一份裁剪盘，只保留
  `/glibc/iperf_testcode.sh`（官方六项测例脚本）。
- 用 P4 的顶层 `kernel-rv` + `disk.img`，官方 QEMU 布局（`-machine virt -bios default
  -m 128M -smp 3 -nographic -no-reboot`，x0 官方裁剪盘、x1 根盘，`snapshot=on`）。
- 每个 trial 外层 `timeout 90s`；成功判据为 `qemu rc=0`、`autorun: done iperf_testcode
  timedout=0` 且六个 `end: success`。
- P2 以前的记录是 RISC-V glibc 4 次中 1 次超时（PARALLEL_UDP）；本轮基线 5 次中
  4 次通过、1 次在 `BASIC_TCP begin` 挂死（`g15-iperf-base-run5.log`，只有
  BASIC_UDP success）。失败时 TCP 连接已经建立（客户端打印了 local port），但之后
  不再打印 interval；挂死位置在不同 trial 中会在 BASIC_TCP、PARALLEL_UDP、
  REVERSE_UDP、REVERSE_TCP 之间变化，不是单一测试脚本问题。

TCP 调试内核日志显示失败时只有一个 listener（`nlisten=1`）、accept 队列为空
（`naq=0`）、连接都被 accept；因此问题不在 acceptor/ listener 选择本身。
调试日志（带 `tcpdbg` 行）保留在 `p5-rv-glibc-iperf-trials.tar.gz` 中。

## 2. `src/kernel/tcp.c` 的修复

1. **重传载荷从未保存**：`tcp_send_seg()` 直接从调用者缓冲区构造并发送报文，但
   `t->tx` 只在 `tcp_alloc()` 分配、从未写入；`tcp_timer()` 重传时却发送
   `t->tx` 指向的旧/未初始化内存。任何数据段或 ACK 丢失都会重传垃圾数据，
   足以解释连接建立后卡死和极低吞吐。
   - 现在 `tcp_send_seg()` 在 `len>0` 时 `memmove(t->tx, data, len)`；定时器重传
     发送的是原 payload。
   - 观察：一个通过 trial 的 BASIC_TCP 从 4.88 KBytes 上升到 8.79 KBytes，
     但吞吐仍受下文窗口限制，远远谈不上正常。
2. **接受队列只有 4 项**：`TCP_ACCEPTQ 4` 小于 `iperf3 -P 5` 的并发连接数；更糟的是
   队列满时旧代码仍完成 SYN/SYN-ACK 握手并创建子 tcb，却不把它挂进 `acceptq`，
   客户端会看到 connected 但永远无人 accept。现在 `TCP_ACCEPTQ 16`，并在队列满时
   直接丢弃 SYN（让客户端重传），分配后到悬挂前再检查一次；失败时 `tcp_free(t)`。
3. **重传间隔 30 ticks（3 s）过长**：改为 `REXMIT_TICKS 10`（1 s）。本内核是
   loopback/虚拟网卡，1 s 的初始重传超时足以安全恢复，同时减少一次丢包造成的
   秒级停顿。
4. **`tcp_timer()` 无锁访问 tcb**：该函数在 boot hart 的时钟中断中执行，会与其它
   hart 的 `tcp_input()`/`tcp_send()` 并发修改 `tx_pending/snd_nxt/state`。
   现在每个 tcb 的处理都在 `acquire(&t->lock)` / `release(&t->lock)` 内进行，
   `tcp_send_seg()` 同样在持锁下调用。RISC-V、LoongArch 均能编译并跑通下面的回归。
5. **`tcp_alloc()` 的 used 检查不是原子 claim**：两个 hart 同时看到 `!used` 会同时
   memset/initlock 同一个 tcb，再共享或破坏连接。现在原子
   `__sync_lock_test_and_set(&tcbs[i].used, 1)` 认领，释放时保留 claim 位不清零；
   `kalloc` 失败时释放 buffer 并清回 used。只有认领成功者才清空其余字段并返回。

## 3. 逐项试验结果（同盘、同 root、90 s 上限）

| 配置（逐项叠加） | 总次数 | 通过 | 失败 | 失败位置 |
| --- | ---: | ---: | ---: | --- |
| 基线（`f82f9de` tcp.c） | 5 | 4 | 1 | run5 `BASIC_TCP` begin（rc=124） |
| `REXMIT_TICKS` 30→10 | 8 | 7 | 1 | run8 `PARALLEL_UDP` begin |
| + `TCP_ACCEPTQ 16`、满队丢 SYN | 10 | 8 | 2 | run3、run4 `PARALLEL_UDP` |
| + 重传载荷复制到 `t->tx` | 10 | 8 | 2 | run9 `REVERSE_UDP`、run10 `REVERSE_TCP` |
| + `tcp_timer` 加 tcb 锁 | 10 | 9 | 1 | run1 `REVERSE_UDP` |
| + `tcp_alloc` 原子 claim（最终配置） | 12 | 11 | 1 | run7 `REVERSE_TCP` |

**结论要如实**：这是顺序的小样本（每项只有 8–12 次，外层 90 秒即判超时），
失败率从基线的 1/5 到最终 1/12 有方向性的改善，但**没有统计显著性，也不能说
flake 已消除**。最终 12 次仍有 1 次 rc=124；在 REVERSE_TCP 的连接建立后继续卡住。
下一步还要查剩余 TCP 状态机/窗口更新/长尾等待（P2 已知没有实现真正的窗口更新和
流控，4 KiB 接收缓冲满时拒绝整段等重传）。本轮修复不改变这条已知限制。

## 4. 最终回归（make all 后的顶层产物）

- `make all`：RISC-V 与 LoongArch 均成功；hash 见 `tests/evidence/p5-artifacts.sha256`。
- RISC-V `scripts/test-usertests.sh riscv`：`ALL TESTS PASSED`
  （`p5-usertests-riscv.log`）。
- RISC-V 官方裁剪盘：musl iperf 6/6 `end: success`；随后 netperf-musl、netperf-glibc
  两组均 `autorun: done ... timedout=0`；整 run 194s（`p5-rv-musl-netperf-reg.log`）。
- LoongArch 官方裁剪盘：glibc iperf 6/6 `end: success`，带 P5 TCP 修复的顶层
  `kernel-la` + `disk-la.img`，38s（`p5-la-glibc-iperf.log`）。
- P4 的 LoongArch /bin applet 修复和 usertests 等不受影响（见 P4）。

## 5. 证据

- `tests/evidence/p5-tcp-trial-summary.txt`：每阶段次数、失败位置、判据和限制。
- `tests/evidence/p5-rv-glibc-iperf-trials.tar.gz`：全部基线/各阶段/调试 trial 串口日志。
- `tests/evidence/p5-rv-musl-netperf-reg.log`、`p5-la-glibc-iperf.log`、`p5-usertests-riscv.log`。
- `tests/evidence/p5-artifacts.sha256`。

---

**2026-12-24 更新**：iperf 偶发挂起的最终根因不是 TCP 重传/窗口，而是内核未保存/恢复用户 FPU 寄存器（见 P11）。本文的 TCP 修复保留有效。
