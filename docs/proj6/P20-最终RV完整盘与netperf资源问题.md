# P20 最终 RV 完整盘（含 killed 修复）与 glibc netperf 资源耗尽定位（2026-12-27）

> 日期：2026-12-27。范围：H1/H7。证据 `tests/evidence/p20-*`；官方盘 `snapshot=on`。

## 1. 结论

- **2026-12-27 最终 RV 完整官方盘 p20（killed 修复后的 kernel-rv）** 走完全部 24 组：
  - **22 组 END**，`ltp-musl`、`ltp-glibc` 300 s 超时；
  - **无 panic、无 watchdog**；`autorun: all test scripts finished`；
  - 运行 14:01:39–16:15:19，耗时 8013 s（约 2h13m）；构建时 git `c2225a1`，kernel-rv 已包含 killed 修复（`271c441` 的逻辑）。
- `netperf-musl` **5/5**；`netperf-glibc` **3/5**，仍是失败项，但比 p18 的 0/5 好：前 3 个 case（UDP_STREAM/TCP_STREAM/UDP_RR）成功，TCP_RR/TCP_CRR 时 netserver 不再监听。
- 新增定位：用只保留 iperf+netperf 的 RV 裁剪盘重放，`netperf-glibc` 在 TCP_CRR 复现失败：
  ```
  netperf: create_data_socket: socket: errno 1 fam AF_INET type SOCK_STREAM prot IPPROTO_TCP errmsg Operation not permitted
  ```
  单独的 netperf 裁剪盘（无 iperf 前置）3 轮均 10/10，说明前置 iperf 组会触发；怀疑 **socket/TCP TCB 池资源耗尽或泄漏**（`socket.c` `NSOCK=64`、`tcp.c` `TCP_NTcb=64`）。已在 P21 修复（两池 64→256）并用 RV/LA 裁剪盘验证；完整盘复测见 P22。

## 2. p20 各组结果

| 组 | musl | glibc |
| --- | --- | --- |
| basic | END | END |
| busybox | **55/55 success** | **55/55 success** |
| lua | **9/9 success** | **9/9 success** |
| libctest | END；**184 Pass** | END；**144 Pass** |
| libcbench | END | END |
| iperf | **6/6 success** | **6/6 success** |
| netperf | **5/5 success** | **3/5** |
| cyclictest | 0/4 | 0/4 |
| lmbench | **END** | **END** |
| unixbench | **END** | **END** |
| iozone | **END** | **END** |
| ltp | 300 s 超时 | 300 s 超时 |

全局：`groups_started:24`、`groups_ended:22`、`panic_lines:0`、`usertrap_lines:38`、`timedout=1_lines:2`、`watchdog_lines:0`。
未实现 syscall：futex 98=35453、fchmodat 53=84、shmget 194=14、semtimedop 216=8、get_robust_list 100=2。

## 3. glibc netperf 复现与定位线索

- 全盘：iperf-glibc 组之后运行 netperf-glibc，前 3 个 case 成功，TCP_RR/TCP_CRR 报 `establish_control could not establish ... port 12865`。
- 裁剪盘 `trim-rv-iperf-netperf.img`（只保留 iperf/netperf 脚本）：同样在 netperf-glibc 的 TCP_CRR 失败，明确报错是 **socket() 返回 EPERM**，即 `sock_alloc()`/`tcp_alloc()` 返回 0（当前实现用 -1 表示失败，映射到 EPERM）。
- 裁剪盘 `trim-rv-netperf.img`（无 iperf）：连续 3 次均 10/10；LA 只保留 netperf 的裁剪盘也是 10/10。因此触发条件与 **前置 iperf 组**相关，而不是 netperf 本身固定失败。
- 修复：P21 将 `NSOCK` 与 `TCP_NTcb` 提高到 256；RV/LA 的 iperf+netperf 裁剪盘均验证 10/10。完整盘复测见 P22。

## 4. 剩余

- H5：futex/clone3/TLS/socketpair/SysV shm；`libcbench`/`cyclictest` 仍未过。
- H6：EXT4 extent 增长（>4 MiB）。
- LTP 两组 300 s 超时。
- glibc netperf 全盘 3/5（见第 3 节）。
- p18 的 killed 修复在 p20 中已包含；p20 证明它消除了“netserver 卡在 select 占端口”的 0/5，但仍存在 TCP 池/资源问题。

## 5. 证据

- `p20-rv-full.log.gz` / `.summary.txt` / `-meta.txt`：最终 RV 全盘。
- `p20-rv-iperf-netperf-repro.log`：只保留 iperf+netperf 的裁剪盘复现（socket EPERM）。
- `p18-rv-netperf-killfix-1/2/3.log`：纯 netperf 裁剪盘 3 轮 10/10。
