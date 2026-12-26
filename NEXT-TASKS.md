# AI Handover — proj6 open work

**Read first:** [`docs/proj6/P16-lmbench组跑通与回归.md`](docs/proj6/P16-lmbench组跑通与回归.md)
and [`docs/proj6/最终状态.md`](docs/proj6/最终状态.md).
The older [`docs/proj6/AI接手-剩余问题与复现指南.md`](docs/proj6/AI接手-剩余问题与复现指南.md)
has exact QEMU commands and evidence index; its top block notes 2026-12-26 updates.

## Snapshot (2026-12-26)

- **Code/tests now:** busybox musl and glibc **55/55 on both RISC-V and LoongArch** (trimmed official disk).
- **2026-12-26 RV full official disk run reached all 24 groups** (musl+glibc): 22 groups END, ltp-musl/glibc timed out at 300s, no panic. lmbench/unixbench/iozone/glibc groups all END. Evidence: `tests/evidence/p17-rv-full-before-select-fix.log`.
  That build's netperf 1/5 was a SIGCHLD-induced select EINTR regression, fixed afterwards; trimmed netperf 10/10 (P17).
- Regressions: RV `usertests -q` `ALL TESTS PASSED`; RV iperf 3/3; musl/glibc busybox 55/55.
- **Still open:** full official **LA** disk; LTP timeouts; H5 pthread/futex/TLS/socketpair/SysV shm;
  H6 EXT4 extent growth (>4 MiB); cyclictest/libcbench; a final RV full-disk rerun with the select fix.

## Priority queue

1. Run the **full official LA disk** (original autorun timeouts, fresh boot) and, if time, a final RV full run
   with the select fix; record per-group markers.
2. H5 threads (clone(CLONE_VM) + futex + TLS) for libcbench/cyclictest.
3. H6 extent growth for >4 MiB files.
4. H7 unixbench / iozone / ltp / glibc group triage.

## Hard constraints

- Never modify official disks: always `snapshot=on`.
- One QEMU at a time; `make all` before switching architectures.
- Do not trust `autorun: done ... status=0` alone; read inner success/FAIL/timeout markers.
- Do not use short-timeout watchdog-killed runs as final evidence.
- Do not claim unverified passes. Save evidence in `tests/evidence/`, update docs,
  commit, and push **GitLab** `main`/`master` (per current user instruction; do not push GitHub).
