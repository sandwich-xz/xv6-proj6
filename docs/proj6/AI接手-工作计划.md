# proj6 接手工作计划（2026-12-22）

> 依据：仓库根 `NEXT-TASKS.md`、`docs/proj6/AI接手-剩余问题与复现指南.md`、`README.md` 及 P2–P8 文档。
> 优先级沿用交接文档的 H1–H7；本文件是接手后的工作计划（非团队原排期），随进展勾选更新。

## 1. 现状快照（2026-12-22）

| 项 | 状态 |
| --- | --- |
| 官方 GitLab | `main`/`master` = `909ecc9a`；181 commits；0 tag；0 未关 Issue/MR |
| GitHub 镜像 | `main`/`master` = `909ecc9a`，与 GitLab 同步 |
| 本机仓库 | WSL Ubuntu-24.04：`/root/oscomp/proj6`（Windows：`\\wsl.localhost\Ubuntu-24.04\root\oscomp\proj6`），工作树干净 |
| 开发环境 | Docker 镜像 `xv6-proj6:latest`（Ubuntu 24.04，apt 走 TUNA）；容器 `xv6-dev`，仓库挂载到容器内 `/xv6` |
| 工具链 | QEMU 8.2.2（RV/LA）、riscv64-linux-gnu-gcc 13.3、loongarch64-linux-gnu-gcc-14 14.2、e2fsprogs |
| 已验证 | `make all` 成功；RISC-V 启动 + ARP/ping OK；`dltest` / `udptest` / `tcptest` 通过 |
| 环境问题（临时解决） | 仓库 Dockerfile 直接构建会失败：① 装了 `gcc-riscv64-unknown-elf`，被 `src/Makefile` 优先选中 → `fence.i` 报 `zifencei`；② 缺 `libc6-dev-riscv64-cross` → `bits/wordsize.h`。已在临时文件 `/root/oscomp/Dockerfile.tuna` 修复（仓库 `Dockerfile` 未改） |
| 新发现的代码问题 | ~~`dynhello` 误判~~ 2026-12-24 已修：`exec.c` 对 PT_INTERP=`/ld.so` 的程序按 xv6 ABI 处理（不判 Linux、auxv 紧跟 argv、不夹 envp）；RV/LA dynhello 恢复通过 |
| 官方测试盘 | 已下载并校验（2026-12-22）：`/root/oscomp/tools/sdcard-rv.img`（sha256 `95973543…e378b8`）与 `sdcard-la.img`（`1aa79d03…b85b50`），与 `tests/evidence/p3-official-disks.sha256` 一致；来源为官方仓库 `oscomp/testsuits-for-oskernel` 的 release `pre-20250615`（https://github.com/oscomp/testsuits-for-oskernel/releases/tag/pre-20250615）；两个盘各 4.0GB，根目录为 `/musl`、`/glibc` 两套测试脚本 |

## 2. 硬约束

- 官方盘只读：QEMU 一律 `snapshot=on`；官方镜像在开发机 `/home/s4ndw1ch/oscomp/tools/`，不覆盖。
- 同一时间只跑一个 QEMU；切换架构前 `make -C src clean`（顶层 `make all` 已自带）。
- 正式结论只用“原超时 + fresh boot”的完整官方盘；短超时诊断盘、watchdog kill 后的结果不采信。
- 不能只看 `autorun: done ... status=0`，要看内层 success/FAIL/timeout 标记。
- 每单元产出：`tests/evidence/` 证据 + `docs/proj6/P9…` 文档 + 更新 README；commit 并推 GitLab/GitHub 的 `main` 与 `master`（首次提交/推送前再向用户确认授权）。
- 不写未验证的通过结论。

## 3. 阶段计划

### 阶段 0：接管复核（已完成，2026-12-22）

- [x] 克隆官方仓库至 WSL；核对 HEAD `909ecc9a`
- [x] Docker 环境搭建；`make all` 通过；RISC-V 自测冒烟（`dltest` / `udptest` / `tcptest`）
- [x] 取得官方 4GB 盘，核对 sha256（两个盘与 `tests/evidence/p3-official-disks.sha256` 完全一致）
- [x] 核对顶层产物 hash（与 `p8-artifacts.sha256` 的差异已查清，见下）
- [x] 通读 P2–P8 文档；确认无残留 QEMU 进程（`ps` 计数为 0）

**验收**：环境可用、官方盘与产物 hash 可核对、无残留进程。

**产物 hash 核对结论**：

- 在容器 `/xv6` 构建的产物与 p8 全部不同：调试信息里的编译路径是 `/xv6/src`，而 p8 证据来自 `/home/s4ndw1ch/oscomp/proj6`。
- 把仓库副本挂到原路径 `/home/s4ndw1ch/oscomp/proj6` 重新 `make all`：`kernel-rv` = `b1ec92f533126c841088f9ba9cb09ac02c9d8ed5a8d7e52f898e57b62d58c735`，与 p8 完全一致 → 源码与 RISC-V 工具链/路径匹配。
- `disk.img` / `disk-la.img` 每次构建哈希都会变：`ext2.img` 规则用 `mkfs.ext2` + `debugfs` 写入当前时间戳，实测两次构建 `ext2.img` 哈希不同（`961844b2…` / `db8c6a95…`），所以磁盘镜像哈希没有跨构建可比性。
- `kernel-la` 在原路径重建仍与 p8 不同（`d1fd40b0…` vs `b318f4cd…`）：RISC-V 内核已完全复现，说明源码/路径不是原因，判断为 LoongArch 交叉编译器版本差异（本环境为 Ubuntu `gcc-14-loongarch64-linux-gnu 14.2.0-4ubuntu2~24.04cross1`），不影响功能验证，待有团队编译机版本时再对。
- 验证副本留在 `/root/oscomp/proj6-canon`（未删除，供复核）。

### 阶段 1：H1 双架构原超时完整官方盘回归（拆小步，按顺序做）

> 规则：一步做完 → 结果落盘/打勾 → 再做下一步。同一时间只跑一个 QEMU；每次 QEMU 前确认无残留 QEMU 进程；官方盘只读（`snapshot=on`）。

#### 1.0 准备与基线（约 5 分钟）
- [x] 启动 `xv6-dev` 容器；确认 `git status` 只有计划文件 untracked
- [x] 容器内 `cd /xv6 && make all`，确认 `kernel-rv`/`kernel-la`/`disk.img`/`disk-la.img` 为当前源码产物
- [x] 复核官方盘 sha256 = `tests/evidence/p3-official-disks.sha256`（一致）
- [x] 确认无残留 QEMU 进程
- 产物：`/root/oscomp/logs/h1-0-prep.log`

#### 1.1 RISC-V 官方盘启动冒烟（约 3 分钟）
- [x] 官方布局启动 `kernel-rv` + `sdcard-rv.img`(x0, `snapshot=on`) + `disk.img`(x1)：`-machine virt -bios default -m 128M -smp 3 -nographic -no-reboot`、virtio-blk-device/mmio bus 0/1、virtio-net-device + user netdev、`-rtc base=utc`
- [x] 确认日志出现 `init: mounted ext4` / autorun 开始（组标记）
- [x] 结束 QEMU（只作冒烟，不作正式证据）
- 产物：`/root/oscomp/logs/h1-1-rv-smoke.log`

#### 1.2 RISC-V 完整盘正式运行（长跑，30 分钟–2 小时）
- [x] fresh boot，原 autorun 超时（不设短超时、不跳过组、不 kill），`snapshot=on`，外层 `timeout 3600`
- [x] 标准输出落 `tests/evidence/p9-rv-full.log`（容器内 `/xv6/tests/evidence/`）
- [x] 记录退出码、耗时、是否被外层 timeout 截断
- 产物：`p9-rv-full.log` + 运行元数据 `/root/oscomp/logs/h1-2-rv-run.txt`

#### 1.3 RISC-V 日志解析（约 15 分钟）
- [x] 逐组提取 `OS COMP TEST GROUP START/END`、`autorun: done ... timedout=...`、组内 success/FAIL
- [x] 写 `tests/evidence/p9-rv-summary.txt`：每组的结论（通过/失败/超时/未跑）+ 失败项清单 + 行号
- [x] 标注是否出现 watchdog kill / panic / 外层截断（有则明示“非完整结论”）
- 产物：`p9-rv-summary.txt`

#### 1.4 LoongArch 官方盘启动冒烟（约 3 分钟）
- [x] 官方布局启动 `kernel-la` + `sdcard-la.img`(x0) + `disk-la.img`(x1)：`-kernel kernel-la -m 1G -smp 3 -nographic -no-reboot`、virtio-blk-pci / virtio-net-pci（`disable-legacy=on`）、`-rtc base=utc`
- [x] 确认到达 init / autorun 开始
- 产物：`/root/oscomp/logs/h1-4-la-smoke.log`

#### 1.5 LoongArch 完整盘正式运行（长跑，30 分钟–2 小时）
- [x] 同 1.2 规则；输出 `tests/evidence/p9-la-full.log`
- 产物：日志 + `/root/oscomp/logs/h1-5-la-run.txt`

#### 1.6 LoongArch 日志解析（约 15 分钟）
- [x] 同 1.3；产出 `tests/evidence/p9-la-summary.txt`

#### 1.7 写 P9 文档 + 更新 README（约 30 分钟）
- [x] 新建 `docs/proj6/P9-双架构完整官方盘回归.md`：环境、命令、结果表、失败归类、证据索引、限制
- [x] 更新 `README.md` 状态表（只写实测结论）
- [x] 更新本计划的勾选

#### 1.8 终检与提交准备
- [x] 复核证据：原始超时、fresh boot、无污染；两份日志 sha256 记录
- [x] 确认无残留 QEMU
- [x] 准备 commit（`docs: H1 双架构完整盘回归结果`）；**push 前先向用户确认**

**验收**：1.0–1.8 全部完成；失败项有归类；文档只写已验证结论。

### 阶段 2：H2 glibc libctest 跑完（已完成，2026-12-23）

- [x] 2.1 准备裁剪盘：官方 sdcard-rv.img 复制 + debugfs，只留 `/glibc/libctest_testcode.sh`（`/root/oscomp/tools/trim-rv-glibc-libctest.img`）；另备 musl 版只留 `/musl/libctest_testcode.sh`
- [x] 2.2 glibc libctest 正式运行（原始 2400s 组超时、外层 3600s）：19:32:25→19:36:45，elapsed 260s，rc=0，217 END / 138 Pass / 79 FAIL，timedout=0，无 panic
- [x] 2.3 失败归类：线程/sem/TLS 25 行、其他 54 行（明细见 p10 summary）
- [x] 2.4 musl libctest 复跑：19:37:50→19:40:38，elapsed 168s，rc=0，217 END / 178 Pass / 39 FAIL，timedout=0，无 panic（与 P6 一致）
- [x] 2.5 写 P10 文档 + 更新 README + commit + push GitLab（推送前 fetch）

**验收**：两组 libctest 均 `timedout=0` 正常结束、无 panic；仍有 39/79 失败项，不算通过。✅（结果已归档）

### 阶段 3：H3 RISC-V glibc iperf 偶发挂起（已完成，2026-12-24）

> 规则：一步做完 → 结果落盘/打勾 → 下一步。每次 QEMU 前确认无残留；官方盘只读 `snapshot=on`；单轮外层 90s。

#### 3.1 准备裁剪盘
- [x] 从官方 `sdcard-rv.img` 复制，debugfs 只留 `/glibc/iperf_testcode.sh` → `/root/oscomp/tools/trim-rv-glibc-iperf.img`
- [x] 记录裁剪盘 sha256、kernel-rv/disk.img 哈希

#### 3.2 基线复现（20–30 轮）
- [x] 写 trial 脚本：每轮 fresh boot，`timeout 90`，判据 = qemu rc=0 + `autorun: done iperf_testcode timedout=0` + 6 个 `end: success`
- [x] 跑基线 30 轮，逐轮日志存 `/root/oscomp/logs/iperf-trials/`，汇总失败阶段与失败率
- [x] 写 `tests/evidence/p11-rv-glibc-iperf-baseline.txt` 汇总

#### 3.3 定位与修复
- [x] 读 `src/kernel/tcp.c` 状态机/重传/接收窗口，结合失败阶段日志
- [x] 最小修复，每次改动单独记录
- [x] 回归：musl libctest 复跑（217/178/39 无变化）+ 多轮 iperf

**3.3 进展记录（2026-12-23）**：
- 3.1 裁剪盘 `/root/oscomp/tools/trim-rv-glibc-iperf.img` sha256 `afe52bd17795cfa948767dc630bfdeff3d829a5e1083f78d0f6c155cfffd0706`；kernel-rv `d54ddf07…`、disk.img `a58a3f15…`。
- 3.2 基线 30 轮：24 过 / 6 挂（rc=124 在 90s 被杀），挂点：PARALLEL_UDP×3（07/24/25）、REVERSE_UDP（12）、PARALLEL_TCP（14）、BASIC_TCP（20）；证据 `tests/evidence/p11-rv-glibc-iperf-baseline.txt` + tar.gz。
- 首修（发送锁）：tcp_send_seg/ip_send/udp_send/ether_send 的静态组包缓冲加 4 把全局锁（net_tcptx/iptx/udptx/ethtx_lock），netinit() 初始化；`make all` 通过。复测 30 轮：27 过 / 3 挂（trial 10 PARALLEL_TCP EAGAIN+fork EPERM、12 REVERSE_UDP、16 PARALLEL_TCP）。
- 调试定位（临时代码已撤，补丁存 `/root/oscomp/logs/h3-lockfix-plus-debug.patch`）：挂起时服务端 iperf3 一直 RUNNING（自旋循环，用户态采样 epc 落在 glibc __mmap/clock_gettime/brk 周围），客户端在 pselect6→l_nap（睡眠在 ticks）；服务端数据连接受端 rx=4000 满而不再读，客户端 tx_pending 重试 7 次后 CLOSED；服务端控制连接 rx=1 未读。现象指向服务端单线程 iperf3 卡在自身事件循环（内核 TCP 缓冲满后拒收 + 无窗口更新/无 ACK 触发，见 3.3 下一步）。

**3.3 定案（2026-12-24）**：根因是内核未保存/恢复用户浮点/向量寄存器。
iperf3 的 `stats_interval * SEC_TO_US`（double->int64）在抢占窗口被别的进程 FPU 覆盖，
`usecs` 变成 0 -> 0 周期 stats 定时器 -> `tmr_run` 每轮到期 -> `iperf_stats_callback`
高频 malloc 累积 -> 服务端内存 1.2MB->124MB 耗尽卡死。修复：每进程保存
fp/fcsr（LA 另加 LSX vs），usertrap 入口保存、返回用户态前恢复，fork 复制、exec 清零。
验证：RV iperf 30/30 + 最终构建 30/30；musl libctest 217/178/39 无回归；
LA iperf 19/20（1 次为启动早期卡死，非 iperf 阶段）；nan/5887450 输出消失。
详见 `docs/proj6/P11-用户浮点寄存器上下文缺失是iperf挂起根因.md`。

#### 3.4 修复后验证
- [x] 修复后 30 轮 iperf trial + 回归，汇总失败率

#### 3.5 文档与推送
- [x] 写 P11 文档 + 更新 README + commit + push GitLab（推送前 fetch）

**验收**：足够轮次稳定通过，或如实给出剩余失败率与根因。

### 阶段 4：H4 busybox 剩余项与 glibc busybox（已完成，2026-12-26）

- [x] `hwclock`：2026-12-24 实现最小 RTC 设备（major 4，init mknod /dev/rtc、/dev/rtc0；ioctl RTC_RD_TIME 0x80247009 返回当前时间）；busybox hwclock 单项 success，musl busybox 52/55→53/55→（rename 后）55/55
- [x] `mv` / `rmdir`：2026-12-24 实现 Linux `renameat`/`renameat2` → `vfs_rename_paths` → ext4 `e4_rename`（目录项移动/nlink/`..` 更新），rmdir 复用已有 e4_unlink（要求目录空）；musl busybox RV/LA 均 **55/55**
- [x] glibc busybox 原超时复跑：2026-12-26 修复 statfs/sysinfo 结构体越界后，RV/LA 均 **55/55 success**，组正常结束（P16）
- [x] musl busybox 52/55 → 55/55（hwclock + mv/rmdir 均已修；RV/LA 各验一轮 55/55）
- [x] 写文档 + 证据、commit + push（glibc busybox 与 lmbench 修复见 P16，2026-12-26）

**验收**：三项失败关闭或给出明确未解原因；无回归。

### 阶段 5：H5 线程模型（最大工程量，预计数天）

- [ ] `clone(CLONE_VM)` 真线程 + futex wait/wake + 线程退出/回收 + TLS 最小实现（目标：`libcbench` pthread 项不再 trap）
- [ ] `socketpair`、SysV shm（`shmget` / `shm_unlink` 等）等 IPC 缺口
- [ ] 跑 `libcbench`、`cyclictest`，按 FAIL 清单逐项收敛
- [ ] 每步回归 usertests -q + 网络组；写文档、commit + push

**验收**：带明确通过数的分组结果（不承诺 100%）。

### 阶段 6：H6 EXT4 rename/rmdir 与 extent 增长（预计 1–2 天）

- [x] VFS inode_ops rename/unlink 目录支持 + Linux `renameat` / `renameat2`（2026-12-24 完成 rename；目录 unlink 已有）
- [x] ext4 目录项移动、目录 nlink 调整、`..` 更新；**未做**：extent 树增长/插入（约 4 MiB 限制）
- [x] 在官方 ext4 盘挂 `/mnt`（`snapshot=on`）做 busybox `mv` / `rmdir`（musl RV/LA 55/55）；大文件回归未做
- [ ] 写文档 + 证据、commit + push（rename 部分 2026-12-24 已提交）

**验收**：`mv` / `rmdir` 通过；大文件写回不受 4 MiB 限制（未做）；`e2fsck` 干净（未验）。

### 阶段 7：H7 其余官方组（按 H1 结果排，持续）

- [ ] `unixbench`：P7 修复后复跑，看 `panic: ilock` 是否消失
- [x] `lmbench`：2026-12-26 已修复 select/pipe、getppid、rlimit、信号、/var/tmp 重定向等根因；RV/LA 裁剪盘 lmbench-musl 组完整结束（P16）；完整官方整盘尚未重跑
- [ ] `iozone`：SysV shm（`shmget` 194 等）
- [ ] `ltp`：超时与大量 FAIL 的归类、逐项收敛
- [ ] `busybox-glibc` / `libcbench` / `cyclictest`（与阶段 5 衔接）

### 阶段 8：顺带项与收尾

- [x] 修 `dynhello` 误判：调整 `exec.c` 的 Linux ABI 判定，不误伤项目自带 `/ld.so` 动态链接；回归官方动态程序（2026-12-24 已修：PT_INTERP 为 `/ld.so` 判为 xv6 ABI、跳过 envp 数组让 auxv 紧跟 argv；RV/LA dynhello 均恢复 `add(2,3)=5`，官方动态 musl libctest 无回归）
- [ ] 把临时 Dockerfile 的修复落进仓库 `Dockerfile`（TUNA 源可选；去掉 unknown-elf + 补 cross libc 头）
- [ ] 分支一致性：`docs/collaboration-acceptance` 仅在 GitLab；是否打 tag/Release 待定
- [ ] 交付文档/答辩材料与最新状态同步

## 4. 风险与对策

| 风险 | 对策 |
| --- | --- |
| 长跑超时 / 机器时间不够 | 每步独立验收入库，不把希望压在一次长跑；短超时只做诊断 |
| 改内核引入回归 | 每次改动固定跑 usertests -q + basic/lua + 本次相关组 |
| 官方盘被污染 | 全程 `snapshot=on`，每阶段开头核对 sha256 |
| 交接文档结论与实测不符 | 以实测为准并更新文档，记入新 P 文档 |
| H5 工程量大拖住整体 | H1/H2 先出完整回归记录，H5 不阻塞评审材料 |

## 5. 需要确认

1. 官方 4GB 盘来源（下载地址 / 开发机 SSH / 其他）
2. 推送方式：按交接文档直接推 GitLab 与 GitHub 的 `main`、`master`，还是先开分支 review
3. 时间节点 / 提交截止日期

## 6. 环境速查

```sh
# 进入开发容器（容器内 /xv6 即 WSL 的 /root/oscomp/proj6）
wsl -d Ubuntu-24.04 -- docker exec -it xv6-dev bash

# 若容器停了先启动
wsl -d Ubuntu-24.04 -- docker start xv6-dev

# 容器内构建（RV + LA）
cd /xv6 && make all
```

关键位置：

| 路径 | 说明 |
| --- | --- |
| `/root/oscomp/proj6` | 仓库（WSL） |
| `/root/oscomp/Dockerfile.tuna` | 临时 Dockerfile（TUNA 源 + 工具链修正） |
| `/root/oscomp/proj6/docs/proj6/AI接手-剩余问题与复现指南.md` | 交接主文档 |
| `/root/oscomp/proj6/NEXT-TASKS.md` | 仓库根入口 |
