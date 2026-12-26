# P15 — statfs/sysinfo 字段修正：libctest 提升，busybox 输出恢复正常（2026-12-26）

P14 修掉了 `statfs`/`sysinfo` 的 128 字节越界写（stack smashing 消失，glibc busybox 55/55）。
P15 继续修正这两个结构体里**填错的字段值**：

- `statfs`：之前没有设置 `f_namelen` 和 `f_frsize`（都是 0），很多程序/测试因此报
  `statvfs` 失败；
- `sysinfo`：之前把 `totalram`/`freeram` 写到了 offset 16/24（实际是 `loads[1]`/
  `loads[2]`），导致 `free` 显示 total=0，`uptime` 的 load average 也不对；
  正确偏移是 offset 32 (`totalram`) 和 40 (`freeram`)，并设置 `procs=1`、
  `mem_unit=1`。

## 1. 代码改动（`src/kernel/syslinux.c`）

```c
// statfs/fstatfs
*(uint64 *)(st + 64) = 255;   // f_namelen
*(uint64 *)(st + 72) = 4096;  // f_frsize

// sysinfo
*(uint64 *)(si + 32) = 128ULL * 1024 * 1024; // totalram
*(uint64 *)(si + 40) = 96ULL * 1024 * 1024;  // freeram
*(uint16 *)(si + 80) = 1;                    // procs
*(uint32 *)(si + 104) = 1;                   // mem_unit = 1 byte
```

## 2. 修复后的效果

### busybox（RISC-V glibc，裁剪盘）

- 仍然 **55/55 success**，0 fail，`timedout=0`；
- `free` 从 `total 0 / used 0 / free 0` 变为
  `Mem: 131072 used 32768 free 98304 shared 0 buff/cache 0 available 98304`；
- `df` 显示 `/dev/root`、`/dev/vda` 的容量数据；
- `uptime` 的 load average 变为 `0.00, 0.00, 0.00`（不再乱数）。
- 日志：`tests/evidence/p15-busybox-glibc-fields.log`。

### RISC-V glibc libctest（官方裁剪盘，原始超时）

| | END | Pass | FAIL |
| --- | ---: | ---: | ---: |
| P10（旧） | 217 | 138 | 79 |
| P14 后复跑（仅 P14 的尺寸修复） | 217 | 139 | 78 |
| **P15 后** | **217** | **141** | **76** |

- `statvfs` 的两条 FAIL（static/dynamic）都消失；
- 组 `autorun: done libctest_testc timedout=0 status=0`，无 panic。
- 日志：`tests/evidence/p15-rv-glibc-libctest.log.gz`。

### RISC-V musl libctest（官方裁剪盘，原始超时）

| | END | Pass | FAIL |
| --- | ---: | ---: | ---: |
| P10（旧） | 217 | 178 | 39 |
| **P15 后** | **217** | **180** | **37** |

- `statvfs` FAIL 消失；
- 组正常结束 `timedout=0`，无 panic。
- 日志：`tests/evidence/p15-rv-musl-libctest.log.gz`。

### 回归

- `make all`（RISC-V + LoongArch）：通过；
- RISC-V `usertests -q`：`ALL TESTS PASSED`；
- 未在 P15 后重跑 LoongArch 专项；P14 的 LA glibc busybox 55/55 仍有效（有独立证据）。

## 3. 结论

- libctest 仍未全过（glibc 76 FAIL / musl 37 FAIL），但 `statvfs` 已通，
  glibc Pass 138→141、musl Pass 178→180；
- busybox 的 `df`/`free`/`uptime` 数值现在符合 sysinfo/statfs 语义；
- full official disk 的 lmbench 阻塞仍开放。
