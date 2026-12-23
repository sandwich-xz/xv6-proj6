# P10 — glibc libctest 完整跑完（H2，2026-12-23）

环境：Docker 镜像 `xv6-proj6`（QEMU 8.2.2），基线 `909ecc9`。裁剪盘由官方 `sdcard-rv.img`（sha256 `95973543…e378b8`）复制后用 `debugfs` 只保留一个 `*_testcode.sh`，全程 `snapshot=on`。

| 裁剪盘 | 保留脚本 | sha256 |
| --- | --- | --- |
| `trim-rv-glibc-libctest.img` | `/glibc/libctest_testcode.sh` | `7a31f49d5769e29ca57b2be67a31417586f8fe35cfd2495b12b40fc68f58b536` |
| `trim-rv-musl-libctest.img` | `/musl/libctest_testcode.sh` | `9cdcb7af7d669e1a98cca893f7901bdc8dedcab521a7743057045142152c2cf4` |

内核/根盘：`kernel-rv` `d54ddf07…`、`disk.img` `a58a3f15…`（与 P9 相同）；QEMU：`-machine virt -bios default -m 128M -smp 3 -nographic -no-reboot`，x0=裁剪盘、x1=`disk.img`；`libctest` 原始 autorun 超时 2400s，外层 `timeout 3600`。

## 1. glibc libctest

- 运行：2026-12-23 19:32:25 → 19:36:45，elapsed 260s，`qemu_rc=0`。
- 结果：`autorun: done libctest_testc timedout=0 status=0`，`autorun: all test scripts finished`。
- **217 个测试段全部有 END**，**138 Pass!**，**79 FAIL**；无 panic、无 usertrap、无 watchdog、无 `timedout=1`。
- 这是 P7 之后首次用原始 2400s 超时把 glibc libctest 跑完（P7 在 300s 短超时下是 189 END / 67 FAIL、未完成）。

失败归类（79 行 FAIL，静态 38 / 动态 41）：

- 线程/信号/IPC 相关（H5，25 行）：`pthread_cancel`、`pthread_cancel_points`、`pthread_cancel_sem_wait`、`pthread_cond`、`pthread_cond_smasher`、`pthread_condattr_setclock`、`pthread_exit_cancel`、`pthread_once_deadlock`、`pthread_robust_detach`、`pthread_rwlock_ebusy`、`pthread_tsd`、`sem_init`、`tls_get_new_dtv`、`tls_init`、`tls_local_exec`
- 其他（54 行，多为独立 libc/系统调用语义）：`clocale_mbfuncs`、`daemon_failure`、`dn_expand_empty`、`dn_expand_ptr_0`、`fgetwc_buffering`、`fnmatch`、`fscanf`、`ftello_unflushed_append`、`fwscanf`、`iconv_open`、`iconv_roundtrips`、`lseek_large`、`mbc`、`printf_fmt_n`、`qsort`、`regex_ere_backref`、`regex_escaped_high_byte`、`rlimit_open_files`、`setjmp`、`sscanf`、`statvfs`、`strftime`、`strtol`、`swprintf`、`syscall_sign_extend`、`utime`、`wcstol`
- 其中 `qsort` 日志出现 `*** stack smashing detected ***: terminated`（FAIL qsort [unknown]）。

## 2. musl libctest 复跑（当前内核）

- 运行：2026-12-23 19:37:50 → 19:40:38，elapsed 168s，`qemu_rc=0`。
- 结果：`autorun: done libctest_testc timedout=0 status=0`；**217 END / 178 Pass / 39 FAIL**；无 panic、无 usertrap。
- 与 P6（P7/P8 之前）结果一致，说明近几轮修改没有让 musl libctest 回退。
- 失败（39 行）：线程/sem/TLS 25 行（`pthread_*`、`sem_init`、`tls_*`，与 glibc 列表对应但没有 `pthread_condattr_setclock`）；其他 8 个名称：`daemon_failure`、`ftello_unflushed_append`、`lseek_large`、`rlimit_open_files`、`setjmp`、`statvfs`、`syscall_sign_extend`、`utime`。

## 3. 证据

| 文件 | 内容 |
| --- | --- |
| `tests/evidence/p10-rv-glibc-libctest.log` | glibc libctest 完整串口日志（105038 B，sha256 `254b4db6…`） |
| `tests/evidence/p10-rv-glibc-libctest-summary.txt` | glibc 分组汇总与 79 条 FAIL |
| `tests/evidence/p10-rv-glibc-libctest-meta.txt` | 起止/耗时/rc/产物/裁剪盘哈希 |
| `tests/evidence/p10-rv-musl-libctest.log` | musl 复跑串口日志（2227440 B，sha256 `27889bc1…`） |
| `tests/evidence/p10-rv-musl-libctest-summary.txt` | musl 汇总与 39 条 FAIL |
| `tests/evidence/p10-rv-musl-libctest-meta.txt` | musl 复跑元数据 |

## 4. 结论与后续

- `libctest` 两组（musl/glibc）现在都能在原始超时下**跑完**（`timedout=0`），不再是“没跑完”；但**仍有失败项（39 / 79）**，不能写成通过。
- 剩余失败以 H5 线程模型为主，其次是非线程 libc/系统调用语义（`qsort` 的 stack smashing、`fscanf`/`sscanf`、`strtol`、`setjmp` 等）；下一步按优先级继续（H5 跑通 pthread 后重跑这两组）。
- 双架构完整盘（H1）仍被 `lmbench` 阻塞，未覆盖 glibc 全组；这两次 libctest 是裁剪盘的定向验证，不等同于完整盘通过。
