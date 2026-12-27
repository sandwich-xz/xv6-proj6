# P19 LoongArch 完整官方盘走完全部 24 组（2026-12-27）

> 日期：2026-12-27。范围：H1/H7。证据 `tests/evidence/p19-*`；官方盘 `snapshot=on`。

## 1. 结论

- **2026-12-27 LoongArch 完整官方 4GB 盘（musl + glibc，原 autorun 超时，fresh boot）** 走完全部 24 个组：
  - **22 组正常 END**，`ltp-musl`、`ltp-glibc` 在 300 s 超时；
  - **无 panic、无 watchdog**，`autorun: all test scripts finished`；
  - 运行 11:27:48–13:57:34（约 8986 s / 2h29m46s）。
- 该运行使用带 `p->killed` 修复的 kernel-la（代码对应提交 `271c441`，meta 里记录的 git hash 是启动时的 `40356e4`，已在该文件补注）。
- **musl netperf 5/5**，确认 killed 修复在 LoongArch 上生效；`netperf-glibc` 为 **3/5**，见第 3 节。
- 这是 LoongArch 首次完整官方盘回归，此前 LA 只跑过裁剪盘。

## 2. 各组结果

| 组 | musl | glibc |
| --- | --- | --- |
| basic | END | END |
| busybox | **55/55 success** | **55/55 success** |
| lua | **9/9 success** | **9/9 success** |
| libctest | END；**184 Pass** | END；**148 Pass** |
| libcbench | END | END |
| iperf | **6/6 success** | **6/6 success** |
| netperf | **5/5 success** | **3/5** |
| cyclictest | 0/4 | 0/4 |
| lmbench | **END** | **END** |
| unixbench | **END** | **END** |
| iozone | **END** | **END** |
| ltp | 300 s 超时 | 300 s 超时 |

全局：`groups_started:24`、`groups_ended:22`、`panic_lines:0`、`usertrap_lines:38`、`timedout=1_lines:2`、`watchdog_lines:0`。

## 3. LA glibc netperf 3/5（未解决）

- 成功：UDP_STREAM、TCP_STREAM、UDP_RR；
- 失败：TCP_RR、TCP_CRR，报 `establish_control could not establish the control connection ... port 12865`；
- 现象是前三个 case 之后 netserver 已经不在监听；组本身正常 END。该问题未定位。随后用只保留 netperf 脚本的 **LA 裁剪盘**复测：musl+glibc 两组均 **10/10 success**（`p19-la-netperf-trim.log`），说明全盘的 3/5 是间歇性/全盘状态相关，并非稳定失败。

## 4. 剩余未实现 syscall（本轮日志统计）

- futex 98：436,833 次
- fchmodat 53：84 次
- **clone3 435：81 次**（H5 线程模型）
- shmget 194：14 次
- semtimedop 216：8 次
- get_robust_list 100：2 次

LTP 两组均在 300 s 内未打印 END；属于 H5/LTP 收敛范围。`usertrap_lines=38` 与 RV 一致，无 panic。

## 5. 遗留

- LA netperf-glibc 的 3/5（TCP_RR/TCP_CRR）；
- LTP-musl/glibc 组超时；
- H5 线程模型（clone3/futex/clone(CLONE_VM)/TLS/socketpair/SysV shm）；
- H6 EXT4 extent 增长（>4 MiB）；
- RV 侧最终 killed 修复尚未再做一次完整全盘（p18 是修复前构建；killed 修复用 trim netperf 3×10/10 验证）。
