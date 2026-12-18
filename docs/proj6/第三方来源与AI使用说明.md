# 第三方来源与 AI 使用说明

赛题要求：功能赛道的源代码与设计方案文档中，必须明确说明所复制的非本队作品内容来源、
与它的区别、以及本队的创新点。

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

## 三、AI 工具使用

开发过程中使用 AI 编程助手完成部分代码草稿与文档，具体约定：

1. AI 生成的代码由队员复核，并在 QEMU 中实测（见测试记录）；本轮 AI 直接生成的范围、验证证据见第五节。
2. 设计决策的最终判断由队员负责：AI 在队伍目标下提出方案并实现，netdev 抽象、传输层分叉、提交范围等由队员决定。
3. 生成的重定位、协议栈代码若与规范不符，以规范为准并记录修正过程。
4. 本文件与最终报告中的"问题与解决"章节，会如实记录 AI 建议被否决或修正的例子。

## 四、本队原创部分

- `kernel/netdev.*`、`kernel/ether.c`、`arp.c`、`ip.c`、`icmp.c`、`udp.c`、`tcp.c`、`socket.c`、`sysnet.c`
- `kernel/virtio_net.c`（两个架构共用队列逻辑，传输层分叉）
- `kernel/arch/loongarch/virtio_net_pci.c`（LoongArch 传输层，待完成）
- `kernel/exec.c` 的 `PT_INTERP`/auxv 支持、`kernel/sysproc.c` 的 `mmap`
- `user/ldstub.c`（动态链接器）、`user/libmath.c`、四个自测程序

## 五、2026-12-18 P1 轮次的 AI 参与记录

本轮 AI 编程助手在队伍给定的目标下，直接生成或修改了以下代码、测试和文档草稿：

- `src/kernel/ext4.c`：可写 EXT4、目录项游标缓存、目录名查找缓存；
- `src/kernel/syslinux.c`：Linux ABI 的 `wait4`/`WNOHANG`、退出状态编码、`kill`/`tkill`/`tgkill`、`stat`/`statx`/`access` 错误码等；
- `src/kernel/proc.c`、`src/kernel/exec.c`：`wait4` 实现、动态 ELF `AT_PHDR` 修复；
- `src/kernel/trap.c`：RISC-V SMP 下全局 ticks 只由 boot hart 推进；
- `src/user/autorun.c`：按目录扫描自动发现官方测试脚本；
- `tests/evidence/p1-*` 与 `docs/proj6/P1-官方测例进展.md` 等测试证据/文档草稿。

AI 自测结果：RISC-V 与 LoongArch 的裁剪官方盘 basic+lua 通过，RISC-V `usertests -q`
通过，RISC-V busybox 组 47/55 并正常结束；iperf/netperf 仍未通过（缺线程/futex）。
这些新增 AI 代码尚需队员在提交前复核确认，人工复核记录由队伍补入。
