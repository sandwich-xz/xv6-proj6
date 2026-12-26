# AI Handover — proj6 open work

**Read first:** [`docs/proj6/P12-lmbench与glibc-busybox.md`](docs/proj6/P12-lmbench与glibc-busybox.md)
and [`docs/proj6/最终状态.md`](docs/proj6/最终状态.md).
The older [`docs/proj6/AI接手-剩余问题与复现指南.md`](docs/proj6/AI接手-剩余问题与复现指南.md)
has exact QEMU commands and evidence index; its top block notes 2026-12-26 updates.

## Snapshot (2026-12-26)

- **Code/tests now:** busybox musl and glibc **55/55 on both RISC-V and LoongArch** (trimmed official disk).
- **lmbench-musl group completed on both architectures** on a trimmed official disk:
  `OS COMP TEST GROUP END lmbench-musl`, `autorun: done lmbench_testco timedout=0 status=0`.
  Evidence: `tests/evidence/p12-rv-lmbench-musl.log`, `p12-la-lmbench-musl.log`.
  This is **not** a rerun of the full official disk; groups after lmbench were not reached.
- Regressions: RV `usertests -q` `ALL TESTS PASSED`; RV iperf 3/3; musl/glibc busybox 55/55.
- **Still open:** full official 4GB disk rerun (RV+LA); H5 pthread/futex/TLS/socketpair/SysV shm;
  H6 EXT4 extent growth (>4 MiB); H7 unixbench/iozone/ltp/glibc groups; glibc lmbench.

## Priority queue

1. Rerun the **full official disk** (original autorun timeouts, fresh boot) now that lmbench no longer blocks;
   verify glibc groups and record per-group markers.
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
