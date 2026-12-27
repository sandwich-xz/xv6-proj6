# P21 socket/TCP 池耗尽修复（2026-12-27）

## 1. 现象

- 2026-12-27 的 RV p20 与 LA p19 两个完整官方盘中，`netperf-musl` 都是 5/5，但 `netperf-glibc` 都是 3/5：前 3 个 case（UDP_STREAM / TCP_STREAM / UDP_RR）成功，随后 TCP_RR / TCP_CRR 报：
  - 全盘日志：`establish_control could not establish the control connection ... port 12865`
  - 裁剪盘复现（只保留 iperf+netperf 脚本）时得到更明确的错误：
    ```
    netperf: create_data_socket: socket: errno 1 fam AF_INET type SOCK_STREAM prot IPPROTO_TCP errmsg Operation not permitted
    ```
- 只保留 netperf 的裁剪盘（无 iperf 前置）连续多轮均 10/10；因此触发条件是前置 iperf 组。

## 2. 根因

- 内核的 `struct sock` 池 `NSOCK` 和 TCP TCB 池 `TCP_NTcb` 都只有 64。
- iperf 组（多次连接、并发、REVERSE 等）之后池中仍有遗留/未及时回收的 socket/TCB；netperf-glibc 运行到 TCP_CRR 时 `sock_alloc()` 或 `tcp_alloc()` 返回 0，`L_socket` 以 -1 返回，用户态看到 EPERM。因此前 3 个 case 还能成功，第 4 个连接失败。

## 3. 修复

- `src/kernel/socket.c`: `NSOCK 64 → 256`
- `src/kernel/tcp.c`: `TCP_NTcb 64 → 256`
- 提交：`df3fc8e`（另 `9bfbcd0` 记录 RV 裁剪盘回归结果）。

## 4. 验证

- RV 裁剪盘 `trim-rv-iperf-netperf.img`：iperf-musl/glibc 与 netperf-musl/glibc 全部 **10/10**（`p21-rv-iperf-netperf-pools.log`）。
- LA 裁剪盘 `trim-la-iperf-netperf.img`：同样 **10/10**（`p21-la-iperf-netperf-pools.log`）。
- 纯 netperf 裁剪盘此前已经 10/10；修复没有改变 lmbench/unixbench/glibc 结果（增加池大小只扩大静态表，未改逻辑）。
- 完整官方盘在修复后的复核见后续 P22（若完成）；本文件只记录裁剪盘验证。

## 5. 证据

- `p21-rv-iperf-netperf-pools.log`、`p21-la-iperf-netperf-pools.log`
- 复现日志：`p20-rv-iperf-netperf-repro.log`
