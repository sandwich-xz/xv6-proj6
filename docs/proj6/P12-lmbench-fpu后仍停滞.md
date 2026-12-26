# P12 — lmbench 在 FPU 修复后仍停滞（2026-12-26）

## 1. 动机

P9 的完整官方盘回归（2026-12-22/23）在 `lmbench-musl` 的 `latency measurements`
处停滞，当时基线是 `909ecc9`（还没有 P11 的用户 FPU/LSX 上下文修复）。
P11（2026-12-24）证明 FPU 寄存器未保存/恢复会让 iperf3 的 double 计时被污染并挂起；
因此需要确认：**lmbench 的停滞是否也能被 FPU 修复解决？**

## 2. 方法

- 代码：最新 `5d6fa99`（功能代码等同于 `bf74bad`，含 P9–P11、rename、RTC 等）。
- 顶层 `kernel-rv` / `disk.img`：本机 VM 中从最新源码 `make all` 生成。
- 官方盘：仍用 `/home/s4ndw1ch/oscomp/tools/sdcard-rv.img` 的副本，裁剪为
  `/tmp/lmbench-only-rv.img`，只保留 `/musl/lmbench_testcode.sh`（其余 musl/glibc
  测试脚本都删除，`snapshot=on`，原官方盘未修改）。
- QEMU：官方 RISC-V 布局（`-machine virt -bios default -m 128M -smp 3 -nographic
  -no-reboot`，`-device virtio-blk-device` x0/x1，`-rtc base=utc`），外层 `timeout 1200`。
- 开始时间：2026-12-26 10:05:00 CST。

## 3. 结果

到 10:08:20（约 3 分 20 秒后）日志依然只有：

```text
#### OS COMP TEST GROUP START lmbench-musl ####
latency measurements
```

没有第一条 `lat_syscall -P 1 null` 的输出，也没有 panic 或其它日志。
为避免占用录制用 VM，本轮在 3 分 20 秒左右主动停止（**不是完整超时后的结论**）。
日志：`tests/evidence/p12-lmbench-retest-rv.log`；元数据：`p12-lmbench-retest-rv-meta.txt`。

## 4. 结论与下一步

- **P11 的 FPU 修复单独并不能解决 lmbench 停滞**；P9 的 H1 阻塞仍在。
- 下一步要针对第一条 `./lmbench_all lat_syscall -P 1 null`：在最新内核下追它最早进入的
  syscall/等待点（可临时加 syscall 跟踪、或配 QEMU gdb/调试打印），确认是缺 syscall、
  阻塞读、定时器/信号语义还是循环条件问题。
- glibc 组仍未跑到，完整 4GB 盘仍不能算全过。
