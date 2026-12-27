# AI Handover — proj6 open work

**Read first:** [`docs/proj6/P20-最终RV完整盘与netperf资源问题.md`](docs/proj6/P20-最终RV完整盘与netperf资源问题.md)
and [`docs/proj6/最终状态.md`](docs/proj6/最终状态.md).
P18/P19 hold the RV/LA full-disk history; the older
[`docs/proj6/AI接手-剩余问题与复现指南.md`](docs/proj6/AI接手-剩余问题与复现指南.md)
has exact QEMU commands and evidence index.

## Snapshot (2026-12-27, after final RV p20)

- **Code/tests now:** busybox musl/glibc **55/55 on RISC-V and LoongArch**; RV
  `usertests -q` passes; busybox/lmbench/unixbench/iozone/iperf and glibc groups
  all reach END on the final RV full disk (see P18).
- **2026-12-27 final RV p20 full official disk (killed fix included):** 24 groups
  started, **22 END** (ltp-musl/glibc timed out at 300s), no panic;
  netperf-musl 5/5, netperf-glibc 3/5 (TCP_RR/CRR after UDP_RR); libctest
  musl 184 Pass, glibc 144 Pass. See P20.
- **p20 netperf-glibc residual:** pure netperf trim image is 10/10, but an
  iperf+netperf trim image reproduces TCP_CRR failure with `create_data_socket:
  socket: Operation not permitted`, suggesting socket/TCP pool exhaustion
  (`NSOCK=64`, `TCP_NTcb=64`) after the iperf groups. Not fixed yet.
- **LA full official disk completed** (2026-12-27 11:27:48–13:57:34): 24 groups
  started, 22 END, ltp-musl/glibc timed out, no panic; netperf-musl 5/5,
  netperf-glibc 3/5; libctest musl 184 Pass, glibc 148 Pass. See P19.
- Evidence: `tests/evidence/p18-*` and `p19-*`; code pushed at `fa571d2` / merged docs.

## Still open

- netperf-glibc 3/5 on both full disks (TCP_RR/TCP_CRR); likely socket/TCP pool
  exhaustion after iperf groups (see P20).
- LTP-musl/glibc 300s timeout; remaining syscalls include futex(98),
  fchmodat(53), shmget(194), semtimedop(216), get_robust_list(100).
- H5 pthread/futex/TLS/socketpair/SysV shm (libcbench/cyclictest).
- H6 EXT4 extent growth (>4 MiB).
- If time: try raising NSOCK/TCP_NTcb or fix the iperf-induced socket/TCB leak,
  then verify with the iperf+netperf trim image.

## Hard constraints

- Never modify official disks: always `snapshot=on`.
- One QEMU at a time; `make all` before switching architectures.
- Read inner success/FAIL/timeout markers, not only `status=0`.
- Do not use short-timeout/watchdog-killed runs as final evidence.
- Save evidence in `tests/evidence/`, update docs, commit, and push GitLab
  `main`/`master` (do not push GitHub).
