# 第三方来源与 AI 使用说明

赛题要求：功能赛道的源代码与设计方案文档中，必须明确说明所复制的非本队作品内容来源、
与它的区别、以及本队的创新点。2026-12-26 区域赛章程进一步要求明确说明 AI 工具名称、
版本、用途及使用方式（如代码生成比例、人工修改比例等），参赛队对最终作品的正确性、
完整性与原创性负全部责任；禁止完全依赖 AI 生成全部或绝大部分核心代码或设计文档。

## 一、基线代码

| 来源 | 用途 | 许可 |
| --- | --- | --- |
| MIT xv6-riscv rev5 | 教学内核原始版本 | MIT |
| 2026 北航扩展版（颜值爆表队，proj34） | 本项目的直接基线：VFS + HAL + 三文件系统 + 双架构 | BSD-2-Clause（随仓库 LICENSE） |

本项目**全部改动**均以该基线的 `main` 分支为参照，交付时提供 `git diff` 生成的补丁。

## 二、参考资料

| 资料 | 用途 |
| --- | --- |
| virtio 1.1 规范 | virtio-net 设备初始化、virtqueue、virtio-pci capability |
| xv6-riscv-book | 内核结构、页表与陷入处理 |
| RISC-V ELF psABI | 重定位类型（RELATIVE / JUMP_SLOT / 64） |
| Linux `ld.so` 行为 | 动态链接器流程对照（仅作参考，未复制代码） |
| Linux ABI 头文件（asm-generic/statfs.h、linux/sysinfo.h 等） | 核对结构体布局/字段偏移；仅作 ABI 对照 |

## 三、AI 工具使用声明（2026-12-26 按新章程更新）

### 3.1 工具名称、版本与用途

| AI 工具 | 版本 / 模型 | 用途与使用方式 | 参与阶段 |
| --- | --- | --- | --- |
| DeepSeek Harness | 客户端 `0.3.0-rc.5`；模型 `deepseek-flash` | AI 编程助手：阅读源码、定位问题、生成/修改代码草稿、编写测试/证据脚本、分析日志、起草文档与 PPT/视频脚本 | P1–P21（2026-12-18 至 2026-12-27） |

> 除上表外，若队员还使用了其他 AI 工具，**必须在提交前按实际补充名称、版本/模型、用途与使用方式**。本文件不能替队伍猜测或省略未登记的工具。

### 3.2 使用方式与责任

1. 队员确定赛题目标、优先级与验收标准；AI 在给定目标下提出实现方案、生成或修改代码草稿、运行/分析测试、起草文档。
2. 对 AI 生成的代码/文档，按队伍约定需由队员复核，并在真实 QEMU 中验证（见 `tests/evidence` 的原始日志）；最终是否合入、取舍与提交由参赛队负责。
3. 设计决策和返工：AI 建议被否决、被修正或回退的情况记录在 `docs/proj6/P1`–`P15` 与 `tests/evidence` 中。
4. 参赛队对最终提交作品的正确性、完整性、原创性与合规性**负全部责任**。

### 3.3 代码生成 / 人工修改比例（2026-12-27 队伍确认）

本仓库的增量实现跨越 P1–P21，其中 AI 助手直接生成或修改了大量代码草稿、测试脚本和文档初稿（包括但不限于网络/协议栈修复、Linux ABI 兼容层、FPU 寄存器上下文、busybox/文件语义修复和测试/文档）。仓库历史没有逐行标记“AI 初稿/人工修改”，**因此无法从 git 统计出可审计的精确百分比**；以下比例必须由队伍在提交前根据实际工作记录填写，已由队伍按开发记录确认：

- AI 参与代码生成/修改的估计比例：**约 60%**
- 人工修改、复核或重写的比例：**约 40%**
- 比例说明：以上由队伍按开发记录估计，非逐行统计；AI 工具为 DeepSeek Harness 0.3.0-rc.5 / deepseek-flash，主要用于代码草稿、日志分析、测试脚本与文档/PPT 草稿；最终代码和结论经队员在真实 QEMU 中复核、修改和验证。
- 人工独立编写或实质贡献的主要部分：谢喆——统筹、socket/sysnet、动态链接与提交；陈泓宇——netdev/ether/arp/ip/icmp/udp/tcp；王雨然——virtio-net、LoongArch virtio-net-pci、双平台构建与排障。

同时请每位成员确认自己能解释所负责模块的设计、实现、调试与验证过程（章程要求线上评审/决赛答辩考察本人掌握程度）。

### 3.4 本文件及文档中的 AI 参与范围（2026-12-18 之后）

- **P1（12-18）**：见第五节；EXT4 写回、`syslinux.c` 多项 ABI、`autorun` 等。
- **P2–P5（12-21）**：网络/SMP 修复、完整盘诊断、无 shebang/`/bin` 兼容、TCP 重传载荷/accept 队列/tcb 并发修复，以及对应的证据和文档草稿。
- **P6–P8（12-21）**：Linux SIGCHLD/等待、`fstat`/`filealloc` 的 stale `f->ip` panic 修复、静态 `/proc` 文件等。
- **P9–P11（12-22 至 12-24）**：双架构完整盘回归、libctest 原始超时、FPU/LSX 上下文保存恢复和 iperf 挂起修复。
- **P12–P13（12-26）**：lmbench 复测与临时 syscall trace（试修未提交）。
- **P14–P15（12-26）**：glibc busybox 的 `statfs`/`sysinfo` 越界写与字段/偏移修正、busybox 双架构 55/55、libctest 重新验证。
- 同期由 AI 起草/更新的文档包括 `README.md`、`docs/proj6/P1`–`P15`、`最终状态.md`、`官方测例结果.md`、10 页演示 PPT、视频脚本/命令卡；均由团队复核后提交。
- 演示视频 `proj6-demo-20261227.mp4`（17:48.9，1920×1080）：9:39–15:04 为 **真实 Windows Terminal 录屏**，在 VM 中直接运行 QEMU，按字符输入 RISC-V 自测、官方 glibc iperf、P15 证据查看和 LoongArch 自测；PPT 页由 `答辩演示.pptx` 渲染并加慢推近/淡入淡出；旁白由团队成员录制；AI 助手编写并运行录制/合成流程；详见 `docs/proj6/演示视频说明.md`。
- PPT 版式使用开源 SLAI-PPT（MIT）的 01 波纹学术模板，换为蓝绿配色并重排全部图表；原模板的校名校徽未使用。

## 四、本队原创部分（相对基线的改动）

- `kernel/netdev.*`、`kernel/ether.c`、`arp.c`、`ip.c`、`icmp.c`、`udp.c`、`tcp.c`、`socket.c`、`sysnet.c`
- `kernel/virtio_net.c`（两个架构共用队列逻辑，传输层分叉）
- `kernel/arch/loongarch/virtio_net_pci.c`（LoongArch 传输层，已实现并用于 55/55 回归）
- `kernel/exec.c` 的 `PT_INTERP`/auxv 支持、`kernel/sysproc.c` 的 `mmap`
- `kernel/ext4.c` 的写回/目录缓存/rename 支持，`kernel/syslinux.c` 的 Linux ABI 兼容层修复
- `user/ldstub.c`（动态链接器）、`user/libmath.c`、四个自测程序
- `user/autorun.c` 的自动发现/按组运行、测试证据与文档体系

## 五、2026-12-18 P1 轮次的 AI 参与记录

本轮 AI 编程助手在队伍给定的目标下，直接生成或修改了以下代码、测试和文档草稿：

- `src/kernel/ext4.c`：可写 EXT4、目录项游标缓存、目录名查找缓存；
- `src/kernel/syslinux.c`：Linux ABI 的 `wait4`/`WNOHANG`、退出状态编码、`kill`/`tkill`/`tgkill`、`stat`/`statx`/`access` 错误码等；
- `src/kernel/proc.c`、`src/kernel/exec.c`：`wait4` 实现、动态 ELF `AT_PHDR` 修复；
- `src/kernel/trap.c`：RISC-V SMP 下全局 ticks 只由 boot hart 推进；
- `src/user/autorun.c`：按目录扫描自动发现官方测试脚本；
- `tests/evidence/p1-*` 与 `docs/proj6/P1-官方测例进展.md` 等测试证据/文档草稿。

AI 自测结果（P1 当时）：RISC-V 与 LoongArch 的裁剪官方盘 basic+lua 通过，RISC-V
`usertests -q` 通过，RISC-V busybox 组 47/55 并正常结束；iperf/netperf 仍未通过。
这些新增 AI 代码需队员复核；**比例已补入第 3.3 节并由队伍确认**。
