# proj6：xv6 网络与动态链接（吉人自有天相）

2026 全国大学生计算机系统能力大赛·操作系统设计赛·中西部与华南区域赛·功能挑战赛道
赛题编号：**proj6**；赛题名称：**xv6 网络和动态链接功能的设计与实现**

- 学校：国防科技大学
- 队伍：吉人自有天相
- 队员：谢喆（队长）、陈泓宇、王雨然
- 指导教师：文艳军

## 这是什么

在 2026 北航扩展版 xv6（已含 VFS 与 HAL，支持 xv6fs/ext2/fat32、RISC-V/LoongArch）之上，
增加三件事：

1. **网络**：virtio-net 驱动（RISC-V 用 virtio-mmio）、ARP / IPv4 / ICMP / UDP / TCP、
   socket 系统调用（socket/bind/sendto/recvfrom/connect/listen/accept），支持环回。
2. **动态链接**：`mmap` 系统调用、`exec` 的 `PT_INTERP` 与 auxv、用户态 `ld.so`
   （按 `DT_NEEDED` 加载共享库、RELATIVE 重定位、JUMP_SLOT 符号解析）。
3. **国密安全通道与国际套件（P22/P24/P25/P26）**：用户态 `libsec` 实现 SM3 / HMAC-SM3 /
   HKDF-SM3、SM4 与 SM4-GCM、SM2 签名/验签/加密解密与 SM2 曲线 ECDH，提供
   **SM2-ECDHE 双向认证握手** 与 PSK 握手套件；P26 新增 **SHA-256、AES-128-GCM、
   ChaCha20-Poly1305** 及 **PSK+AES-128-GCM/SHA256、PSK+ChaCha20-Poly1305/SHA256**
   两套国际算法套件；内核侧补 ChaCha20 DRBG 支撑 `/dev/urandom`、Linux `getrandom`
   与 TCP 初始序号；P28 增加可选 `virtio-rng` 启动期硬件熵源（无设备回退计时种子）；
   P25 新增内核安全 socket `socksec`：用户态握手后装入流量密钥，
   内核 `read/write` 自动完成 SM4-GCM 记录层加解密，关闭时尽力发送 close_notify。
   另实现 IPv4 分片/重组（UDP 载荷上限 4068 B）。详见
   `docs/proj6/P22-国密安全通道与随机数加固.md`、`docs/proj6/P24-SM2握手与IP分片大UDP.md`。

## 结项声明（v1.0，2026-12-31 功能冻结）

- 赛事提交版本：区域赛提交为 `b5d9aa3`（2026-12-27，已交）；赛后增强 P24–P30 的最终提交为 **`27a8c17`**，作为本仓库 v1.0 交付版本。
- **功能冻结**：不再新增功能模块；后续只做缺陷修复与文档修正。
- 赛事要求的网络、动态链接、国密通道功能与官方测试均已完成并留有证据（见下方测试表与 `交付-20261226/提交检查清单-20261226.md`）。
- 以下内容明确**超出本项目范围、不做**（不再列为“未完成”）：
  - 完整 TLCP/TLS 证书链、ASN.1 解析与 PKI（当前为预置演示身份 + 私有握手套件）；
  - 内核 `socksec` rekey/重协商；
  - UDP 载荷 >4068 B 的进一步扩展；
  - SM2 常时间化的形式化验证与功耗/微架构侧信道测试；
  - 4 GB 官方盘 24 组全量重跑（提交前 P18/P19 已在双架构跑完并记录；赛后仅改动可选密码/随机数路径，已用双架构裁剪盘 iperf+netperf 22/22、sectest、ksectest 回归）。
- 需要人工/平台侧完成的事项见 `D:\竞赛\操作系统赛\proj6-团队待办.md` 与交付清单。

## 快速上手

```sh
cd src
make ARCH=riscv TOOLPREFIX=riscv64-linux-gnu- kernel/kernel fs.img
make ARCH=riscv TOOLPREFIX=riscv64-linux-gnu- qemu
# LoongArch（不再需要 riscv64-linux-gnu-gcc）
make ARCH=loongarch TOOLPREFIX=loongarch64-linux-gnu- kernel/kernel fs.img
# 或根目录 make all 一次生成 kernel-rv / kernel-la / disk.img / disk-la.img
```

启动后可直接运行以下自测程序：

| 命令 | 验证内容 |
| --- | --- |
| `dltest` | 用户态加载 libmath.so，调用 add/mul/fib |
| `dynhello` | PT_INTERP + ld.so 动态链接，调用库函数 |
| `udptest` | UDP socket 环回收发 |
| `tcptest` | TCP 三次握手 + 双向收发 |
| `sectest` | 安全通道自测：urandom、PSK 正/反例、SM2-ECDHE 正例/错公钥、AES-128-GCM/SHA256、ChaCha20-Poly1305/SHA256（7 项） |
| `secserver &` 然后 `secclient` | 真实 TCP 加密回显（默认 SM2-ECDHE+SM4-GCM；`-p`/`-k` PSK；`-a aes`/`-a chacha` 国际套件） |
| `ksectest` | 内核安全 socket 自测：SM2 握手 → `socksec` 装入密钥 → 明文 `read/write` 自动加解密回显、错流量密钥被拒 |
| `nettest2` | 传输层自测：同端口连续两轮 TCP、EOF(0)、UDP 1472/4000/4068B 环回、冷 ARP 阻塞；`nettest2 udpecho` 供宿主机大 UDP 回显测试 |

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
| `src/user/libsec/` | 国密算法库（SM3/SM4/SM4-GCM/HMAC/HKDF）与 PSK 握手、记录层 |
| `src/user/{secclient,secserver,sectest}.c` | 安全通道客户端/服务端/自测程序 |
| `src/kernel/rng.c` | 内核 ChaCha20 DRBG（`/dev/urandom`、`getrandom`、TCP ISS） |

## 当前状态（2026-12-30 更新）

| 项 | 状态 |
| --- | --- |
| RISC-V 网络 | 通过（ARP/ICMP/UDP/TCP 自测） |
| 动态链接 | 通过（PT_INTERP + .so + JUMP_SLOT） |
| RISC-V 官方盘 basic+lua（裁剪盘） | 通过（0 Assert Fatal、18 lua success、0 unexpected scause） |
| LoongArch 官方盘 basic+lua（裁剪盘） | 通过（0 Assert Fatal、18 lua success、0 unexpected trapcause） |
| RISC-V usertests -q | 通过（`ALL TESTS PASSED`） |
| EXT4 写回 | 基础写/创建/删除/截断、`rename`/`rmdir` 已支持；extent 增长未实现，新建文件仍受 single-indirect 约 4 MiB 限制 |
| autorun 自动发现 | 通过（按目录扫描 + 脚本内 group 标记；已知组按稳定顺序运行） |
| RISC-V busybox musl（裁剪盘） | **55/55 success**（2026-12-24：RTC 设备修 hwclock，Linux `renameat/renameat2` + ext4 rename 修 mv/rmdir；2026-12-26 复跑仍 55/55），组正常结束 |
| glibc busybox（裁剪盘） | **RISC-V 55/55；LoongArch 55/55**（2026-12-26 P14/P15：修复 statfs/sysinfo 结构体 copyout 越界写及字段偏移导致 `*** stack smashing detected ***`），组 timedout=0 |
| iperf / netperf | 通过（RISC-V 与 LoongArch，musl/glibc；官方裁剪盘。RISC-V glibc iperf 偶发挂起已根治：根因是用户 FPU/LSX 寄存器未随进程保存/恢复，修复后 RV 30/30（两轮共 60 次）、LA 19/20（1 次为启动早期卡死），见 P11） |
| 完整官方测试盘 | 2026-12-27 RV 与 LA 完整官方盘（musl+glibc，原超时）均走完全部 24 组：各 22 组 END，ltp-musl/glibc 300 s 超时，无 panic（P18/P19/P20）。最终 RV p20：netperf-musl 5/5、glibc 3/5；LA 也是 musl 5/5、glibc 3/5。纯 netperf 裁剪盘仍 10/10，但 iperf+netperf 裁剪盘可复现 `socket: EPERM`；P21 将 `NSOCK`/`TCP_NTcb` 64→256 后两架构裁剪盘均 10/10。 |
| libctest（RISC-V 裁剪盘，原始超时） | **2026-12-26 P15 后复跑：musl 217 END / 180 Pass / 37 FAIL；glibc 217 END / 141 Pass / 76 FAIL**；均 timedout=0、无 panic，`statvfs` 已通过（P10 旧计数 178/39、138/79） |
| LoongArch 启动 / 网卡 | 通过（virtio-pci；补齐各 hart 异常入口后连续 40/40 次启动，磁盘读走快速路径） |
| LoongArch busybox musl（裁剪盘） | **55/55 success**（2026-12-24，rename/rmdir + hwclock 修复后） |
| lmbench-musl（裁剪盘，双架构） | **整组跑完**（2026-12-26）：RISC-V/LoongArch 均 `group END`、`autorun: done ... timedout=0`；此前卡在 `latency measurements` 已修复（P16） |
| 国密安全通道（P24） | SM2 公钥/签名/ECDH 通过 GM/T 向量与 gmssl 交叉校验；宿主机 **79/79**；双架构 `sectest` **5/5**（PSK 正/反、SM2-ECDHE 正/错公钥）；`secserver`/`secclient` 默认 SM2-ECDHE 回显与 close_notify 正常 |
| 内核安全 socket（P25） | 新增 `SYS_socksec=34`：用户态 SM2/PSK 握手后把 tx/rx 密钥装入内核，内核 SM4-GCM 记录层对 `read/write` 自动加解密；双架构 `ksectest` **2/2 PASS**（正例回显 + 错流量密钥拒绝），原 socket/官方网络测例无回归；官方裁剪盘 iperf+netperf 双架构 22/22 success |
| 密码学补全（P26） | SM2 公钥加密/解密（C1\|\|C3\|\|C2，gmssl 交叉验证）；SHA-256/HMAC/HKDF、AES-128-GCM、ChaCha20-Poly1305 与两套 PSK 国际套件；内核 socksec close_notify；宿主机 **112/112**、双架构 `sectest` **7/7**、`ksectest` **2/2**；官方裁剪盘 22/22 success |
| 内核多套件（P27） | 内核 `socksec` 扩展到 AES-128-GCM 与 ChaCha20-Poly1305（76 字节参数含 cipher；兼容旧 40 字节 SM4 参数）；内核 close_notify 同步支持三种 AEAD；双架构 `ksectest` **4/4 PASS**；官方裁剪盘 iperf+netperf 双架构 22/22 success |
| 硬件熵源（P28） | 可选 `virtio-rng` 启动期 32 字节硬件随机数混入 DRBG 种子（RISC-V MMIO v1/v2 + LoongArch PCI modern）；无设备时静默回退原计时种子。QEMU 追加 `-device virtio-rng-device,bus=virtio-mmio-bus.2` 或 `-device virtio-rng-pci,disable-legacy=on` 即可验证；无设备官方裁剪盘回归 22/22 success |
| SM2 常时间化（P29） | 标量乘改 double-and-add-always；点加/倍点、模加减用掩码选择去除秘密相关分支；宿主机 112/112、双架构 sectest 7/7、ksectest 4/4 均通过；非形式化验证，仍有非法参数/罕见拒绝分支 |
| SM2 密钥交换（P30） | 实现完整 GM/T 0003.3 双向密钥交换协议（ZA/ZB、x̄、tA/tB、U/V、KDF、SB/SA 确认）与私有握手套件 `0xe005`（SM2-KEX + SM4-GCM/SM3），`secclient/secserver -a kex`；宿主机 129/129、双架构 sectest 8/8、双架构端到端回显通过、RV ksectest 4/4、官方裁剪盘 22/22 |
| 内核随机数（P22） | `/dev/urandom` 与 Linux `getrandom` 改走 ChaCha20 DRBG，TCP ISS 用 `rng_u32()`；QEMU 无 virtio-rng，当前为演示级熵源 |
| 传输层 P23/P24 修复 | FIN/EOF/accept-state/SIGCHLD、TCB 回收与二次 bind、帧长 1458→1472、冷 ARP 待发、LoongArch 构建解耦；P24 新增 IPv4 分片/重组，UDP 载荷上限提升至 **4068 B**（>4068 仍不支持）。`nettest2` 双架构 4/4（1472/4000/4068B）；宿主机 UDP 1458/1459/1472/2000/4068 回显 5/5；官方裁剪盘 iperf+netperf 双架构 22/22 success |

## 合规

- 许可证：沿用基线的 BSD-2-Clause（见 `src/LICENSE`）
- 参考与第三方来源：xv6-riscv rev5、2026 北航扩展版、virtio 规范
- AI 辅助：使用 DeepSeek Harness（0.3.0-rc.5，模型 deepseek-flash）等 AI 编程助手参与代码与文档草稿；工具、版本、用途、参与范围见 `docs/proj6/第三方来源与AI使用说明.md`（队伍确认：AI 代码生成/修改约 60%，人工修改、复核或重写约 40%）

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
| `docs/proj6/P12-lmbench-fpu后仍停滞.md` | 2026-12-26 复测：在 P11 FPU 修复后的最新代码上只跑 lmbench-musl，仍在 `latency measurements` 停滞 3m20 无输出（非完整超时）；后续由 P16 解决 |
| `docs/proj6/P13-lmbench初步跟踪.md` | 2026-12-26 lmbench 临时 syscall trace：循环在 `benchmp_interval`→`init_timing`→`compute_enough` 的 getrusage/clock_gettime 校准；试填 rusage 与 RISC-V 高分辨率时钟均未解决（未提交试修） |
| `docs/proj6/P14-glibc-busybox-55of55.md` | 2026-12-26 glibc busybox 52/55→55/55（RISC-V），LoongArch 也 55/55：`statfs` 120B、`sysinfo` 112B，原 128B copyout 越界写破坏 stack canary；已修并回归 |
| `docs/proj6/P15-statfs-sysinfo字段修正与libctest改进.md` | 2026-12-26 P15：补 statfs `f_namelen`/`f_frsize`，修 sysinfo `totalram`/`freeram` 偏移与 `mem_unit`；glibc libctest 141/76、musl 180/37，`statvfs` 通过，busybox `df`/`free`/`uptime` 输出正常 |
| `docs/proj6/P16-lmbench组跑通与回归.md` | 2026-12-26 P16：lmbench-musl 双架构裁剪盘整组跑完；根因链（select/pipe、getppid、rlimit、信号、/var/tmp 等）、回归与限制；证据 `p16-*` |
| `docs/proj6/P17-完整官方RV盘与SIGCHLD修复.md` | 2026-12-26 P17：RV 完整官方盘首次走完 24 组（22 END，LTP×2 超时）；SIGCHLD/rt_sigsuspend 修复与 netperf select 回归修正；证据 `p17-*` |
| `docs/proj6/P18-最终RV完整盘与SIGKILL残留修复.md` | 2026-12-27 P18：最终 RV 全盘 24 组（22 END，LTP×2 超时）；netperf-glibc 0/5 的 SIGKILL/select 残留根因与修复（trim 3×10/10）；LA 全盘启动；证据 `p18-*` |
| `docs/proj6/P19-LoongArch完整官方盘回归.md` | 2026-12-27 P19：LA 完整官方盘全 24 组（22 END，LTP×2 超时）；netperf-musl 5/5、netperf-glibc 3/5；证据 `p19-*` |
| `docs/proj6/P20-最终RV完整盘与netperf资源问题.md` | 2026-12-27 P20：最终 RV 全盘（killed 修复后）22 END；netperf-glibc 3/5；iperf+netperf 裁剪盘复现 socket EPERM，疑似 socket/TCP 池耗尽；证据 `p20-*` |
| `docs/proj6/P21-socket与TCP池耗尽修复.md` | 2026-12-27 P21：NSOCK/TCP_NTcb 64→256；RV/LA iperf+netperf 裁剪盘均 10/10；证据 `p21-*` |
| `docs/proj6/P22-国密安全通道与随机数加固.md` | 2026-12-29 P22（M1）：SM3/SM4/SM4-GCM/HMAC/HKDF、PSK 握手与记录层、secclient/secserver/sectest；内核 ChaCha20 DRBG 与 TCP ISS 加固；证据 `p22-*` |
| `docs/proj6/P23-传输层修复与冷ARP大UDP.md` | 2026-12-30 P23：FIN/EOF 与 accept 状态、SIGCHLD 不再打断阻塞 I/O、TCB/端口回收与二次 bind、virtio 帧长 1458→1472、冷 ARP 待发队列、LoongArch 构建解耦；证据 `p23-*` |
| `docs/proj6/P24-SM2握手与IP分片大UDP.md` | 2026-12-30 P24：SM2 签名/验签/ECDH、SM2-ECDHE 双向认证握手套件（保留 PSK）、IPv4 分片/重组与大 UDP 4068B、`sendto` 返回长度；证据 `p24-*` |
| `docs/proj6/P25-内核安全socket与记录层.md` | 2026-12-30 P25：内核 `socksec` 系统调用、每 socket 内核 SM4-GCM 记录层（序列表/AAD/认证/解密）、SM2 握手后装密钥、明文 `read/write` 自动加密；证据 `p25-*` |
| `docs/proj6/P26-SM2加密与国际算法套件.md` | 2026-12-31 P26：SM2 公钥加密/解密（C1\|\|C3\|\|C2）、SHA-256/AES-128-GCM/ChaCha20-Poly1305、PSK 国际算法套件、内核 socksec close_notify、strip 解决 xv6fs 单文件上限；证据 `p26-*` |
| `docs/proj6/P27-内核socksec多套件支持.md` | 2026-12-31 P27：内核 socksec 支持 SM4-GCM/AES-128-GCM/ChaCha20-Poly1305 三种 AEAD（76 字节参数）、ksectest 4 项；证据 `p27-*` |
| `docs/proj6/P28-virtio-rng启动熵源.md` | 2026-12-31 P28：可选 virtio-rng 启动期硬件熵（RISC-V MMIO v1/v2 + LoongArch PCI），无设备回退计时种子；证据 `p28-*` |
| `docs/proj6/P29-SM2常时间化改进.md` | 2026-12-31 P29：SM2 标量乘 double-and-add-always、点运算/模加减掩码选择、无秘密位分支；证据 `p29-*` |
| `docs/proj6/P30-SM2密钥交换协议.md` | 2026-12-31 P30：完整 GM/T 0003.3 SM2 双向密钥交换协议（SA/SB 确认）、SM2-KEX 握手套件 0xe005、secclient/secserver `-a kex`、宿主机 129/129 与双架构 8/8；证据 `p30-*` |
| `docs/proj6/AI接手-剩余问题与复现指南.md` | 2026-12-21 **AI 接手入口**：当前状态、H1–H7 未完成问题、QEMU 复现命令、临时盘与证据索引 |
| `NEXT-TASKS.md` | 仓库根快速入口，指向详细 AI 接手文档与优先事项 |
| `docs/proj6/第三方来源与AI使用说明.md` | 基线/参考资料、AI 工具名称/版本/用途/使用方式声明与章程合规（比例栏待队伍按实际填写） |
| `docs/proj6/答辩演示.pptx` | 12 页答辩幻灯片（蓝绿配色，SLAI 01 波纹学术版式，MIT 模板；含 P18–P21 完整盘、netperf 与扩池结果） |
| `docs/proj6/答辩讲稿.md` | 23 段视频文稿：12 页幻灯片 + 11 段实机演示旁白（对应 17:48 成片） |
| `docs/proj6/答辩问答准备.md` | 2026-12-26 更新：最新数据、AI 合规、系统演示与线上答辩要点、逐项已知不足 |
| `docs/proj6/演示视频脚本.md` | 索引到 `答辩讲稿.md`；旧的 17 段 v3 脚本已作废 |
| `docs/proj6/演示视频说明.md` | 蓝绿版成片 `proj6-demo-20261227.mp4`（17:50.4，1920×1080，团队配音）的章节时间轴、录制方法、动效与哈希 |
| `docs/proj6/演示命令卡.md` | 录制用命令卡：RISC-V/LoongArch 实机演示、可选 iperf 裁剪盘、预期输出与替补方案 |
| `docs/proj6/交接说明.md` | 环境、构建、运行、代码地图 |
| `docs/proj6/协作规范.md` | 分支、提交、评审、分工 |
| `docs/proj6/第三方来源与AI使用说明.md` | 合规声明 |

## 演示视频

- 成片（17:50.4，1920×1080，蓝绿版 12 页 PPT + 真实终端录屏，团队配音）：[百度网盘：吉人自有天相汇报视频.mp4](https://pan.baidu.com/s/1aek3vlECrGpiVqqtz5yv-g?pwd=v6k9)（提取码 `v6k9`）
- 完整字幕：[proj6-demo-20261227.srt](docs/proj6/演示视频/proj6-demo-20261227.srt)
- 制作方式与时间轴：[演示视频说明.md](docs/proj6/演示视频说明.md)

## 图文文档（Word）

- [proj6-设计实现文档.docx](docs/proj6/word/proj6-设计实现文档.docx)（16 页，含 8 幅图：7 幅自绘机理/数据图 + 1 张真实录屏截图；宋体/黑体论文排版）
- [proj6-测试与验证报告.docx](docs/proj6/word/proj6-测试与验证报告.docx)（6 页，含数据图与验证矩阵）
- 图片源文件：[docs/proj6/figures](docs/proj6/figures/)（图 1–7，可由仓库内脚本重建）
