# proj6：xv6 网络与动态链接（吉人自有天相）

2026 全国大学生计算机系统能力大赛·操作系统设计赛·中西部与华南区域赛·功能挑战赛道
赛题编号：**proj6**；赛题名称：**xv6 网络和动态链接功能的设计与实现**

- 学校：国防科技大学
- 队伍：吉人自有天相
- 队员：谢喆（队长）、陈泓宇、王雨然
- 指导教师：文艳军

## 这是什么

在 2026 北航扩展版 xv6（已含 VFS 与 HAL，支持 xv6fs/ext2/fat32、RISC-V/LoongArch）之上，
增加两件事：

1. **网络**：virtio-net 驱动（RISC-V 用 virtio-mmio）、ARP / IPv4 / ICMP / UDP / TCP、
   socket 系统调用（socket/bind/sendto/recvfrom/connect/listen/accept），支持环回。
2. **动态链接**：`mmap` 系统调用、`exec` 的 `PT_INTERP` 与 auxv、用户态 `ld.so`
   （按 `DT_NEEDED` 加载共享库、RELATIVE 重定位、JUMP_SLOT 符号解析）。

## 快速上手

```sh
cd src
make ARCH=riscv TOOLPREFIX=riscv64-linux-gnu- kernel/kernel fs.img
make ARCH=riscv TOOLPREFIX=riscv64-linux-gnu- qemu
```

启动后可直接运行以下自测程序：

| 命令 | 验证内容 |
| --- | --- |
| `dltest` | 用户态加载 libmath.so，调用 add/mul/fib |
| `dynhello` | PT_INTERP + ld.so 动态链接，调用库函数 |
| `udptest` | UDP socket 环回收发 |
| `tcptest` | TCP 三次握手 + 双向收发 |

开机自检会自动完成：ARP 请求 → 收到网关应答 → ping 网关（打印 RTT）。

## 目录

| 路径 | 说明 |
| --- | --- |
| `src/kernel/netdev.*` | 网卡抽象（对齐 `blockdev`） |
| `src/kernel/virtio_net.c` | virtio-net 驱动（mmio / pci 共用队列逻辑） |
| `src/kernel/{arp,ip,icmp,udp,tcp}.c` | 协议栈 |
| `src/kernel/socket.c`、`sysnet.c` | socket 层与系统调用 |
| `src/kernel/exec.c`、`sysproc.c` | PT_INTERP / auxv / mmap |
| `src/user/ldstub.c` | 用户态动态链接器（构建为 `/ld.so`） |
| `src/user/{dltest,dynhello,udptest,tcptest}.c` | 自测程序 |

## 当前状态（2026-12-26）

| 项 | 状态 |
| --- | --- |
| RISC-V 网络 | 通过（ARP/ICMP/UDP/TCP 自测） |
| 动态链接 | 通过（PT_INTERP + .so + JUMP_SLOT） |
| RISC-V 官方盘 basic+lua（裁剪盘） | 通过（0 Assert Fatal、18 lua success、0 unexpected scause） |
| LoongArch 官方盘 basic+lua（裁剪盘） | 通过（0 Assert Fatal、18 lua success、0 unexpected trapcause） |
| RISC-V usertests -q | 通过（`ALL TESTS PASSED`） |
| EXT4 写回 | 基础写/创建/删除/截断已支持；新建文件受 single-indirect 约 4 MiB 限制，尚无 rename/extent 增长 |
| autorun 自动发现 | 通过（按目录扫描 + 脚本内 group 标记；已知组按稳定顺序运行） |
| RISC-V busybox musl（裁剪盘） | **55/55 success**（2026-12-24：RTC 设备修 hwclock，Linux `renameat/renameat2` + ext4 rename 修 mv/rmdir；2026-12-26 复跑仍 55/55），组正常结束 |
| RISC-V busybox glibc（裁剪盘） | **55/55 success**（2026-12-26：修 statfs/sysinfo 结构体越界），组正常结束（P16） |
| iperf / netperf | 通过（RISC-V 与 LoongArch，musl/glibc；官方裁剪盘。RISC-V glibc iperf 偶发挂起已根治：根因是用户 FPU/LSX 寄存器未随进程保存/恢复，修复后 RV 30/30（两轮共 60 次）、LA 19/20（1 次为启动早期卡死），见 P11） |
| 完整官方测试盘 | 2026-12-22/23 H1 双架构完整盘：跑完 8 个 musl 组后卡在 lmbench；该阻塞 2026-12-26 已在裁剪盘修复（RV/LA lmbench-musl 整组完成，P16），但完整盘尚未重跑，glibc/unixbench/iozone/ltp 组仍未回归，不能算完整通过（见 P9、P16） |
| libctest（RISC-V 裁剪盘，原始超时） | musl 217 END / 178 Pass / 39 FAIL；glibc 217 END / 138 Pass / 79 FAIL；两组均 timedout=0 正常结束、无 panic（P10，2026-12-23） |
| LoongArch 启动 / 网卡 | 通过（virtio-pci；补齐各 hart 异常入口后连续 40/40 次启动，磁盘读走快速路径） |
| LoongArch busybox musl（裁剪盘） | **55/55 success**（2026-12-24，rename/rmdir + hwclock 修复后） |
| LoongArch busybox glibc（裁剪盘） | **55/55 success**（2026-12-26），组正常结束（P16） |
| lmbench-musl（裁剪盘，双架构） | **整组跑完**（2026-12-26）：RISC-V/LoongArch 均 `group END`、`autorun: done ... timedout=0`；此前卡在 `latency measurements` 已修复（P16） |

## 合规

- 许可证：沿用基线的 BSD-2-Clause（见 `src/LICENSE`）
- 参考与第三方来源：xv6-riscv rev5、2026 北航扩展版、virtio 规范
- AI 辅助：开发过程中使用 AI 工具生成部分代码与文档，均须队员复核并在 QEMU 中验证；参与范围见 `docs/proj6/第三方来源与AI使用说明.md`

## 文档索引

| 文件 | 内容 |
| --- | --- |
| `docs/proj6/设计方案.md` | 十章：背景、架构、实现、踩坑、测试数据、分工 |
| `docs/proj6/最终状态.md` | 功能矩阵、性能数据、已知短板、提交清单 |
| `docs/proj6/P1-官方测例进展.md` | P0 后官方测例进展、本轮修复与剩余缺口 |
| `docs/proj6/P2-网络与SMP修复.md` | 2026-12-21 双架构 iperf/netperf、TCP 修复、LoongArch 各 hart 异常入口修复与最终证据 |
| `docs/proj6/P3-完整盘普查与脚本兼容修复.md` | 2026-12-21 完整盘普查、无 shebang 脚本与 `/bin` 工具、sched/clock 修复及剩余失败 |
| `docs/proj6/P4-LoongArch普查与execve-ENOENT修复.md` | 2026-12-21 LoongArch 完整盘诊断普查与 Linux execve 缺文件返回 ENOENT 的修复 |
| `docs/proj6/P5-TCP重传并发修复与iperf抖动.md` | 2026-12-21 TCP 重传载荷、accept 队列、tcb 并发 claim 修复与 glibc iperf 抖动试验 |
| `docs/proj6/P6-libctest-SIGCHLD等待与结果.md` | 2026-12-21 libctest 的 SIGCHLD/rt_sigtimedwait 最小支持；musl 组 217 测试段/39 FAIL；glibc ilock 根因见 P7 |
| `docs/proj6/P7-libctest-panic-ilock根因与文件描述符ip修复.md` | 2026-12-21 修复 filealloc 复用 stale f->ip 导致 fstat(pipe) panic ilock；glibc libctest 推进到 189 测试段/67 FAIL 后 300s 超时，无 panic |
| `docs/proj6/P8-busybox-52of55-静态proc.md` | 2026-12-21 init 增加静态 /proc/mounts、meminfo、swaps、uptime；busybox 49/55→52/55，剩余 hwclock/mv/rmdir |
| `docs/proj6/P9-双架构完整官方盘回归.md` | 2026-12-22/23 H1 双架构完整官方盘回归：8 个 musl 组结果、lmbench 阻塞、超时/提前终止说明与证据 |
| `docs/proj6/P10-libctest-glibc完成与musl复跑.md` | 2026-12-23 H2：glibc libctest 在原始 2400s 超时下跑完（217 END / 138 Pass / 79 FAIL），musl 复跑（217 END / 178 Pass / 39 FAIL）与失败归类 |
| `docs/proj6/P11-用户浮点寄存器上下文缺失是iperf挂起根因.md` | 2026-12-24 H3 根因：用户 FPU/LSX 寄存器未保存/恢复 → iperf3 统计定时器 usecs=0 → 服务端高频 malloc 耗尽内存卡死；修复后 RV iperf 30/30、musl libctest 无回归、LA 19/20 |
| `docs/proj6/P16-lmbench与glibc-busybox.md` | 2026-12-26 H4/H7：glibc busybox 双架构 55/55；lmbench-musl 双架构裁剪盘整组跑完；根因链、限制与证据索引 |
| `docs/proj6/AI接手-剩余问题与复现指南.md` | 2026-12-21 **AI 接手入口**：当前状态、H1–H7 未完成问题、QEMU 复现命令、临时盘与证据索引 |
| `NEXT-TASKS.md` | 仓库根快速入口，指向详细 AI 接手文档与优先事项 |
| `docs/proj6/第三方来源与AI使用说明.md` | 基线/参考资料、AI 参与范围和复核要求 |
| `docs/proj6/答辩演示.pptx` | 15 页答辩幻灯片 |
| `docs/proj6/答辩问答准备.md` | 16 个可能被追问的问题及证据 |
| `docs/proj6/演示视频脚本.md` | 18–20 分钟录制脚本 |
| `docs/proj6/交接说明.md` | 环境、构建、运行、代码地图 |
| `docs/proj6/协作规范.md` | 分支、提交、评审、分工 |
| `docs/proj6/第三方来源与AI使用说明.md` | 合规声明 |
