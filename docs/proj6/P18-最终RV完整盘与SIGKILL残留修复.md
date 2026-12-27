# P18 最终 RV 完整盘回归与 SIGKILL 残留修复（2026-12-27）

> 日期：2026-12-27。范围：H1/H7。证据见 `tests/evidence/p18-*`；官方盘 `snapshot=on`。

## 1. 结论

- **2026-12-27 最终 RV 完整官方盘（musl + glibc，原 autorun 超时，fresh boot）** 再次走完全部 24 组：
  - 22 组 `OS COMP TEST GROUP END` 且 `autorun: done ... timedout=0`；
  - `ltp-musl`、`ltp-glibc` 在 300 s 超时，无 END；
  - 无 panic、无 watchdog；`autorun: all test scripts finished`；耗时 7508 s（09:15:42–11:20:55）。
- 该构建（`40356e4`，已含 select/ppoll 不被打断的修复）中：
  - `netperf-musl` **5/5 success**，确认 select SIGCHLD 修复有效；
  - `netperf-glibc` **0/5**，定位为 SIGKILL 之后 netserver 仍卡在 select（该死循环不检查 `p->killed`），旧进程继续占住 12865 端口；**已修复**为 select/ppoll/nanosleep 检查 `p->killed`（提交 `271c441`）。
- 修复后裁剪盘 netperf（musl+glibc 两个组）连续 3 轮均 **10/10**（总计 30/30，`p18-rv-netperf-killfix-1/2/3.log`）。
- **LoongArch 完整官方盘**已于 2026-12-27 11:27:48 启动（使用 killed 修复后的 kernel-la），结果另见 P19/后续记录。

## 2. p18 RV 完整盘各组结果

| 组 | musl | glibc |
| --- | --- | --- |
| basic | END | END |
| busybox | **55/55 success** | **55/55 success** |
| lua | **9/9 success** | **9/9 success** |
| libctest | END；**184 Pass** | END；**144 Pass** |
| libcbench | END | END |
| iperf | **6/6 success** | **6/6 success** |
| netperf | **5/5 success** | 0/5（此构建的 SIGKILL 残留问题） |
| cyclictest | 0/4 | 0/4 |
| lmbench | **END** | **END** |
| unixbench | **END** | **END** |
| iozone | **END** | **END** |
| ltp | 300 s 超时 | 300 s 超时 |

全局：`groups_started:24`、`groups_ended:22`、`panic_lines:0`、`usertrap_lines:38`、`timedout=1_lines:2`、`watchdog_lines:0`。日志大小 2.5 MB。

## 3. SIGKILL 残留根因与修复

`netperf_testcode.sh` 在每个组结尾执行 `kill -9 $server_pid`，但 netserver 多数时间阻塞在 select 循环里。`ksignal()` 置 `p->killed=1` 并唤醒睡眠进程，但原 select/ppoll 循环只检查信号 pending、不检查 `p->killed`，因此 netserver 被唤醒后继续睡眠，永远不退出，端口 12865 一直占用。于是下一个 glibc netperf 组的客户端连到旧的、已标记 killed 但尚未清理的 netserver：第一次连接唤醒后老进程在 usertrap 中被清理，后续请求就没有服务器了，表现为 UDP_STREAM `recv_response_timed_n: no response received`，随后 4 项全部 `no netserver`。

修复：

- `pselect6` / `ppoll` 循环开头检查 `if (p->killed) return -1;`；
- `nanosleep` / `clock_nanosleep` 循环检查 `!p->killed`；
- 已有的 `trap.c` 在系统调用返回后会因 `killed(p)` 执行 `kexit(-1)`，所以会真正回收进程并释放 socket/端口。

验证：`trim-rv-netperf.img`（仅保留 musl/glibc 的 netperf 脚本）修复后三轮均 10/10；前两次运行的 9/10/10 与 0/5 现象不再复现。

## 4. 剩余

- RV 完整盘 p18 是在 killed 修复前构建的；killed 修复靠裁剪盘 netperf 3×10/10 验证，尚未再做一次完整 RV 全盘（时间允许时补）。
- **LA 完整盘正在进行**（11:27 启动），是当前最大未验证项。
- LTP 两组仍 300 s 超时；p18 中未实现 syscall：futex 98（54k 次）、fchmodat 53（84）、shmget 194（14）、semtimedop 216（8）、get_robust_list 100（2）。这些属于 H5 线程/IPC 与 LTP 收敛范围，未在本次修改。
- libcbench/cyclictest 仍受线程模型限制（H5）。

## 5. 证据

- `p18-rv-full.log` / `.summary.txt` / `-meta.txt`：完整 RV 全盘（含 netperf-glibc 0/5 现象）。
- `p18-rv-netperf-killfix-1.log`、`-2.log`、`-3.log`：修复后三轮 trim netperf 各 10/10。
- 相关代码提交：`271c441`（killed 检查）、`124585a`（合并队友文档后推送）。
