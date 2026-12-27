# AI Handover — proj6 open work

**Read first:** [`docs/proj6/P18-最终RV完整盘与SIGKILL残留修复.md`](docs/proj6/P18-最终RV完整盘与SIGKILL残留修复.md)
and [`docs/proj6/最终状态.md`](docs/proj6/最终状态.md).
P16/P17 hold the lmbench/glibc-busybox and RV full-disk history; the older
[`docs/proj6/AI接手-剩余问题与复现指南.md`](docs/proj6/AI接手-剩余问题与复现指南.md)
has exact QEMU commands and evidence index.

## Snapshot (2026-12-27, after LA full disk)

- **Code/tests now:** busybox musl/glibc **55/55 on RISC-V and LoongArch**; RV
  `usertests -q` passes; busybox/lmbench/unixbench/iozone/iperf and glibc groups
  all reach END on the final RV full disk (see P18).
- **2026-12-27 p18 RV full official disk:** 24 groups started, **22 END**
  (ltp-musl/glibc timed out at 300s), no panic. netperf-musl 5/5;
  netperf-glibc 0/5 due SIGKILL leaving netserver stuck in select. Fixed by
  checking `p->killed` in select/ppoll/nanosleep (`271c441`); trim netperf is
  **3x 10/10** after the fix. p18 itself was built just before this last fix.
- **LA full official disk completed** (2026-12-27 11:27:48–13:57:34): 24 groups
  started, 22 END, ltp-musl/glibc timed out, no panic; netperf-musl 5/5,
  netperf-glibc 3/5 (TCP_RR/CRR after netserver disappears); libctest musl 184
  Pass, glibc 148 Pass; lmbench/unixbench/iozone all END. See P19.
- Evidence: `tests/evidence/p18-*` and `p19-*`; code pushed at `fa571d2` / merged docs.

## Still open

- LA netperf-glibc 3/5 in the full run (TCP_RR/TCP_CRR after netserver
  disappears); the subsequent trimmed LA netperf retest was 10/10, so this is
  intermittent/state-dependent.
- LTP-musl/glibc 300s timeout; remaining syscalls include futex(98),
  fchmodat(53), shmget(194), semtimedop(216), get_robust_list(100).
- H5 pthread/futex/TLS/socketpair/SysV shm (libcbench/cyclictest).
- H6 EXT4 extent growth (>4 MiB).
- If time: rerun final RV full disk with the `p->killed` fix (currently validated
  only by trim netperf 3×10/10).

## Hard constraints

- Never modify official disks: always `snapshot=on`.
- One QEMU at a time; `make all` before switching architectures.
- Read inner success/FAIL/timeout markers, not only `status=0`.
- Do not use short-timeout/watchdog-killed runs as final evidence.
- Save evidence in `tests/evidence/`, update docs, commit, and push GitLab
  `main`/`master` (do not push GitHub).
