# P23：传输层“正常通信”缺陷修复（FIN/EOF、端口复用、帧长、冷 ARP、LoongArch 构建）

日期：2026-12-30
基线：`bb59429`（P22 之后）。本轮只改传输层与构建，不动加密协议。

## 1. 背景

按“正常通信”标准评估时，P22 及之前的网络栈暴露出 5 个问题：

1. TCP 服务端收不到 EOF、`close()` 不保证发 FIN；
2. 同一次启动第二次 `tcptest` 失败（`bind failed`）并可能挂起；
3. 外部 UDP 载荷超过 1458 B 失败；
4. 冷 ARP 时 `connect()` 立即返回 -1；
5. 文档化的 LoongArch 全量构建在无 RISC-V 交叉编译器的环境失败。

本轮逐条修复并补了回归测试。

## 2. 修复内容

### 2.1 FIN / EOF / accept / SIGCHLD（`src/kernel/tcp.c`、`proc.c`、`tcp.h`、`socket.c`）

- **accept 只交出握手完成的连接**：
  - `tcp_accept()` / `tcp_accept_ready()` 只接受 `T_ESTAB` 或 `T_CLOSE_WAIT`（对端握手后立刻发 FIN 也算已建立）的子 TCB；
  - `T_SYN_RCVD` 子连接不再被 accept 提前返回，避免应用在握手未完成时 close，导致 `tcp_close()` 无 FIN 可发；
  - 子 TCB 增加 `parent` 指针：第三次握手 ACK 把状态推进到 `T_ESTAB` 时唤醒监听者；RST/超时进入 `T_CLOSED` 时唤醒监听者，`tcp_accept()` 会清掉这些死连接，不会永久卡住；
  - accept 取出连接时清空 `parent`，避免指向已释放/复用的监听 TCB；
  - 关闭监听 socket 时把 acceptq 中未处理的子连接标记为 `CLOSED` 并转 orphan，由定时器回收。
- **close/FIN**：
  - 阻塞写本来就在每段后等待 ACK；本轮在 `tcp_send()` 检测写等待期间连接进入 `T_CLOSED` 时返回 -1，不再把失败当成功；
  - 保留 `fin_pending`（最后数据段未 ACK 时延后 FIN，避免覆盖重传记录）；`tcp_timer()` 在数据段重传耗尽后不再直接丢弃 FIN，而是尽力在 `txseq+txlen` 处补发一次 FIN 并跟踪重传；
  - `tcp_close()` 在 `T_SYN_RCVD` 被关闭时也会清理状态并唤醒监听者；
  - `tcp_close()` 发送 FIN 失败时显式置 `T_CLOSED` 并 wakeup，而不是停在未知状态。
- **SIGCHLD 不再打断阻塞网络 I/O**：
  - `sigpending()` 改为只有安装了用户处理函数（handler > 1）的 pending 信号才返回真；
  - 默认 SIGCHLD（handler 0/1）只保留 pending 位，`read()/accept()/connect()` 不再在子进程退出时误返回 `-4 (EINTR)`；
  - SIGALRM/SIGUSR1/SIGCHLD 有真实 handler 时仍按原语义中断。

### 2.2 TCB/端口生命周期（`tcp.c`、`socket.c`）

- 新增 `tcp_free_if_closed()`：`sock_free()` 关闭 socket 后，如果 TCB 已是 `T_CLOSED`（典型：监听 socket），立刻释放槽位与端口，第二次 `bind` 不再失败。
- `tcp_bind()` 忽略 `orphan` 的 TCB：已关闭 socket 后处于 `FIN_WAIT/TIME_WAIT/CLOSED` 的遗留连接不占端口；存活的 listener（`orphan=0`）仍然按原 `SO_REUSEADDR` 规则冲突检查。
- `tcp_timer()` 从“只处理 tx_pending”改为遍历所有 used TCB：
  - `T_TIME_WAIT` 超过 `TCP_TIME_WAIT_TICKS=20`（约 2 s）后回收 TCB；
  - `T_CLOSED && orphan` 立即（下一 tick）回收；
  - 补齐 `T_LAST_ACK` 收到 FIN ACK 后转 `T_CLOSED` 的状态迁移（原实现会永远停在 LAST_ACK）；
  - 收到对端 FIN 进入 `T_TIME_WAIT` 时记录 `tw_time`；
  - 半开子连接握手重试耗尽进入 `T_CLOSED` 时唤醒监听者。
- `tcp_readable()` 不再用 `naq > 0` 表示监听可读，避免 SYN 尚未完成握手就把监听 socket 标成可读。

### 2.3 帧长错误（`src/kernel/virtio_net.c`）

- `net_transmit()` 收到的是**完整 Ethernet 帧**（含 14 B 头），原检查 `len > ETH_MTU(1500)` 把上限卡成 1500，
  导致最大 UDP 载荷 = 1500 − 14 − 20 − 8 = **1458 B**。
- 改为检查 `len > NET_PKT_MAX(1514)`，并把 `txbuffer` 扩为 `NET_PKT_MAX + 16` 以容纳 virtio-net 头（10/12 B）。
- 结果：单帧 UDP 载荷上限恢复到协议正确的 **1472 B**（1500 − 20 − 8）。
- **未实现**：IPv4 分片/重组，因此 UDP 载荷 > 1472 B 仍不支持（属于已知边界，见第 4 节）。

### 2.4 冷 ARP（`src/kernel/ip.c`、`arp.c`、`net.h`）

- `ip_send()` 找不到下一跳 MAC 时不再直接返回 -1：
  - 把已构造好的 IP 包放入 8 项静态待发队列，返回 0（TCP 可正常进入重传跟踪）；
  - 随后发送 `arp_request(dst)`；
  - 队列满时才返回 -1。
- `arp_input()` 更新 ARP 表后调用 `ip_arp_flush(spa)`：在 `net_iptx_lock` 下按目标 IP 取出待发包，用刚学到的 MAC 调 `ether_send()` 补发。
- 效果：冷 ARP 下 `tcp_connect()` 不再瞬时失败；SYN 排队并在 ARP 回复后发出，若仍失败由 TCP 重传定时器继续重试。
  测试中连接 10.0.2.3:80 时控制台收到 `arp: 10.0.2.3 is-at 52:55:0a:00:02:03`，`connect` 阻塞 70 tick 后才返回 -1（修复前 0 tick 内返回）。

### 2.5 LoongArch 构建解耦（`src/Makefile`）

- `ext2.img` 原来无条件依赖 `user/static-hello-linux`、`user/asm-hello-linux`，而这两个 gitignore 的 RISC-V Linux 二进制由硬编码的 `riscv64-linux-gnu-gcc` 规则生成；
  即使只构建 LoongArch，也会先要求 RISC-V 交叉编译器。
- 修改：按 `ARCH=riscv` 条件化这两个依赖/写入步骤与两条规则；LoongArch 的 `ext2.img` 不再包含这两个 RISC-V 专用测试程序，也不再调用 `riscv64-linux-gnu-gcc`。
- 验证：删除 `src/user/static-hello-linux`、`src/user/asm-hello-linux` 后，从 clean 执行 `make ARCH=loongarch kernel/kernel fs.img` 返回 0，构建日志中 `riscv64-linux-gnu-gcc` 调用次数为 0。

## 3. 验证

### 3.1 新增自测程序 `src/user/nettest2.c`（已加入 UPROGS/fs.img）

| 测试 | 内容 | RV | LA |
| --- | --- | --- | --- |
| [1] | TCP 同端口回显连续两轮（立即 bind/listen + close/FIN + 客户端读 EOF 0） | OK | OK |
| [2] | 客户端 write 后 close：服务端 read 得到数据后再读得 0（不是 -4） | OK | OK |
| [3] | UDP 环回 1472 字节逐字节校验 | OK | OK |
| [4] | 冷 ARP：connect 到 10.0.2.3:80 不再瞬时 -1（70 tick 超时；控制台有 ARP 回复） | OK | OK |

- 两架构 `nettest2` 均 **4/4 PASS**；`tcptest` 同一次启动连续运行两次均通过；
- `sectest` 两架构仍 **3/3 PASS**（P22 无回归）。

### 3.2 宿主机 ↔ guest UDP 回显（`nettest2 udpecho`）

- 宿主机 Python 分别发送 1458 / 1459 / 1472 字节报文到 guest 7777，guest 回显；
- 两架构各 **3/3 逐字节一致**：
  - RV：`tests/evidence/p23-udpecho-rv-host.log`、`p23-udpecho-rv.log`
  - LA：`tests/evidence/p23-udpecho-la-host.log`、`p23-udpecho-la.log`
- 说明：1458 是修复前上限；1459 是原 14 字节判断错误的关键用例；1472 是无分片 UDP 的协议上限。

### 3.3 官方测例回归

- 用官方 4 GB 盘 `snapshot=on` 复制裁剪盘，只保留 `/musl` 与 `/glibc` 下的
  `iperf_testcode.sh` 与 `netperf_testcode.sh`，其余 `*_testcode.sh` 用 debugfs 删除。
- `make all` 生成最终 `kernel-rv/kernel-la/disk.img/disk-la.img` 后运行：
  - RISC-V：iperf（musl+glibc，6×2）+ netperf（musl+glibc，5×2）= **22/22 success**，
    `autorun: all test scripts finished`（136 s）；
  - LoongArch：同样 **22/22 success**，autorun 正常结束（193 s）。
- 日志：`tests/evidence/p23-trim-rv-iperf-netperf.log`、`tests/evidence/p23-trim-la-iperf-netperf.log`。
- **未重跑**完整 4 GB 官方盘（24 组）与 libctest/lmbench 等非网络组；这些结果仍以 P18–P21 为准，不能写成“P23 后全套已重跑”。

### 3.4 构建

- `make all`（RV + LA 清构建）返回 0；
- LoongArch 无 RISC-V 交叉编译器前置的验证见 2.5。

## 4. 明确限制（仍不是通用 TCP/IP）

- 无 IPv4 分片/重组：UDP 单包上限 **1472 B**，超过仍会失败（或由发送端分片，本栈不支持）；
- TCP 仍为停等（一次一个未确认段）、无滑动窗口/SACK/乱序重组/拥塞控制，窗口字段仍未使用；
- `TIME_WAIT` 采用 20 tick（约 2 s）的演示级回收，不是 RFC 793 的 2MSL；
- ARP 待发队列固定 8 项，无老化/重试退避/认证；队列满时 `ip_send()` 返回 -1；
- 无 TCP keepalive、无 SYN cookie、无 RST 统一生成策略；
- 本轮修复不改变 P22 加密层，不把 `sectest` 通过等同于“整机网络栈完备”。

## 5. 复现命令

```sh
cd ~/oscomp/proj6
make all

# 在 xv6 shell 中（两个架构各自运行）：
#   nettest2
#   tcptest
#   tcptest
#   sectest
#   nettest2 udpecho        # 配合宿主机 Python 发送 1458/1459/1472 字节

# 官方裁剪盘（需先把官方 sdcard-{rv,la}.img 复制为 /tmp/p23-trim-{rv,la}.img，
# 用 debugfs 删除除 iperf/netperf 外的 *_testcode.sh）：
# QEMU 命令见 docs/proj6/AI接手-剩余问题与复现指南.md 的官方布局。
```

## 6. 本轮变更文件

- `src/kernel/tcp.c`、`src/kernel/tcp.h`
- `src/kernel/socket.c`
- `src/kernel/proc.c`
- `src/kernel/ip.c`、`src/kernel/arp.c`、`src/kernel/net.h`
- `src/kernel/virtio_net.c`
- `src/Makefile`
- `src/user/nettest2.c`
- `tests/evidence/p23-*`
- 本文档
