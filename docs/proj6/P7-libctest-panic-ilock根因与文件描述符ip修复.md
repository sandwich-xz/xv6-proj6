# P7 — `panic: ilock` 根因与文件描述符 `f->ip` 修复（2026-12-21）

本页记录 P6（`e8ed8f7`）之后定位到的、在 libctest-glibc 中暴露的
`panic: ilock` 根因与修复。该 panic 也曾在 RISC-V unixbench / busybox-glibc
watchdog 杀进程后出现；本轮确认并修复了其中的 **stale file->ip on pipe/socket**
路径。

## 1. 症状与诊断

在只用 glibc libctest 的裁剪官方盘上，libctest-glibc 进入 `entry-static.exe fscanf`
时触发 `panic: ilock`。临时在 `ilock` 中加入以下诊断：

- `myproc()`：pid=24，name=`entry-static.ex`，cwd `/mnt/glibc`，cwd ref=6；
- `ip=0x80293ef0, ref=0, inum=68, type=0, valid=0`；
- `ra` 映射到 `syslinux.c` 的 `L_newfstatat`/`L_fstat` 的 `ilock(ip)` 调用。

再在 Linux fstat 分支打印参数：

- `num=79`（newfstatat/fstatat；等价 fstat 分支），`a0=3`（fd 3），`a1` 指向空字符串
  （AT_EMPTY_PATH），`ubuf=...`；
- `lfd(3)` 得到的 file 对象 `type=1`（FD_INODE）、`ref=1`，其
  `f->ip=0x80293ef0`，指向 ref=0 的已释放 inode 68。

打开/引用跟踪（`p7-ilock-debug-trace.log`）显示：

- 前一个 `fdopen` 测试临时文件 inode 68 被打开、fileclose、unlink 后正常释放；
- 紧接的 `fscanf` 测试开始后没有任何 `G15OPEN`（openat）记录就进入 fstat；
- 该 fd 3 实际来自 `pipe(p)`：`pipealloc` 通过 `filealloc()` 复用一个旧 `struct file`，
  只设置了 `type=FD_PIPE`，**没有清掉上一次使用留下的 `f->ip`**；
- Linux `L_fstat`/`L_newfstatat` 无条件执行 `ip = f->ip; ... ilock(ip);`，不检查
  `f->type`，于是对 pipe 的 `fstat` 去锁一个 ref=0 的旧 inode，触发 `panic: ilock`。

## 2. 修复

1. `src/kernel/file.c` 的 `filealloc()`：重新分配时 `f->ip = 0`，避免任何
   pipe/socket 或其他非 inode-backed 文件继承旧的 inode 指针。
2. `src/kernel/syslinux.c` 的 Linux fstat/fstatat 块：
   - 只有 `f->type == FD_INODE || f->type == FD_DEVICE` 时才把 `f->ip` 当作 inode；
   - `f` 初始化为 0，避免正常路径 bailing 时使用未初始化指针；
   - 对 `FD_PIPE` / `FD_SOCK` 分别返回 `S_IFIFO (0x1000)` / `S_IFSOCK (0xC000)` 的
     st_mode，而不是伪 T_DEVICE 模式。

（`filealloc` 还清零 sock/nonblock/cloexec；本轮新增 ip 清零。原有 FD_INODE/FD_DEVICE
的 open 路径会紧接着设置 f->ip，不受影响。）

## 3. 实际效果（RISC-V 官方裁剪盘，定向 glibc libctest）

- **修复前**：glibc libctest 在 `fscanf` 处 panic；诊断运行只完成 8 个 test END、
  2 个 FAIL 就停在 `panic: ilock`。
- **修复后**：不再 panic。`fscanf` 本身以 `FAIL fscanf [status 1]` 结束（scanf
  语义失败，不是内核崩溃），继续执行 `fwscanf` 等后续测试。
- 该定向根盘的 libctest timeout 是 300s：修复后的 glibc libctest 在 300s 到点时已经
  产生 **189 个 test END 标记、67 条 FAIL 行**，运行到
  `entry-dynamic.exe pthread_robust_detach` 时被 watchdog 结束
  （`autorun: done libctest_testc timedout=1 status=0`）。**该组还没有完成/通过**；
  需要原 2400s 超时下再跑，看能否完成全部测试。无 panic。

## 4. 回归（`make all` 后的顶层产物）

- `make all`：RISC-V + LoongArch 编译成功；`p7-artifacts.sha256`。
- RISC-V `usertests -q`：`ALL TESTS PASSED`（`p7-usertests-riscv.log`）。
- LoongArch 官方裁剪盘 glibc iperf：6/6 success，`timedout=0`，38s
  （`p7-la-glibc-iperf.log`）。
- P6 的 libctest-musl 结果未在本轮重跑（P6 为 217 测试段/39 FAIL）；P5 的 TCP 修复
  保留。

## 5. 仍未完成 / 后续

- 原 2400s libctest 超时下继续跑 glibc libctest，确认是否能完整结束；剩余 FAIL 中
  很多是 pthread/sem/TLS、utime/statvfs 等未实现语义。
- `panic: ilock` 在 unixbench 和 busybox watchdog kill 后的实例尚未复跑确认是否
  都是同一条 stale f->ip 路径；本轮只对 libctest 的 fstat-on-pipe 做了因果验证。
- busybox 剩余项、`libcbench` pthread、TCP iperf 长尾、EXT4 rename/extent 增长仍开放。

## 6. 证据

- `tests/evidence/p7-ilock-summary.txt`（根因和结果汇总）
- `p7-ilock-debug-trace.log`、`p7-ilock-stat-before.log`、`p7-ilock-panic-before.log`
- `p7-rv-glibc-libctest.log`（修复后定向 glibc libctest 日志）
- `p7-usertests-riscv.log`、`p7-la-glibc-iperf.log`
- `p7-artifacts.sha256`
