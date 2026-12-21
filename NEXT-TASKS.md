# AI Handover — proj6 open work

**Read this first:** [`docs/proj6/AI接手-剩余问题与复现指南.md`](docs/proj6/AI接手-剩余问题与复现指南.md) — it has the current status, exact QEMU commands, temporary disk paths, evidence index, and a ready-to-use prompt for the接手 AI.

## Snapshot (2026-12-21)

- Repo on the VM: `/home/s4ndw1ch/oscomp/proj6` (GitLab/GitHub `main` and `master`).
- Latest functional commit: **`8edd29b` (P8)**. The handover commit adds only docs/evidence.
- No QEMU test should still be running; the last long libctest run was stopped on request and its partial log is saved.
- Top-level `kernel-rv`, `kernel-la`, `disk.img`, `disk-la.img` were built by `make all` from P8 source.

## Current state at a glance

- `make all` (RV+LA): OK. RV `usertests -q`: **ALL TESTS PASSED** (`tests/evidence/p8-usertests-riscv.log`).
- RISC-V musl busybox: **52/55**; only `hwclock`, `mv`, `rmdir` remain.
- RISC-V glibc iperf: **intermittent hang not fixed**. P5 fixes reduced the trial failure rate (final 11/12 passed), but one hang at `REVERSE_TCP` remains. See P5 evidence.
- RISC-V `libctest-musl`: group finished, 217 test END / 39 FAIL (P6).
- RISC-V `libctest-glibc`: `fscanf` panic fixed by P7; 300s short-timeout diagnostic reached 189 END / 67 FAIL; longer run was stopped by the user at 109 END / 39 FAIL — **not completed**.
- LoongArch glibc iperf smoke: 6/6 success (P7).
- Full original-timeout official 4GB disk regression (RV + LA): **not done** (only diagnostic surveys with short timeouts exist).
- `libcbench` / `cyclictest`: need pthread (`clone(CLONE_VM)`/futex/TLS) etc.
- `lmbench` stall, `unixbench` old `panic: ilock` (P7 may have fixed the shared cause; not retested), `iozone` SysV shm missing, `ltp` timeout: still open.
- EXT4 `rename`/`rmdir` and extent growth: not implemented (no rename syscall code in repo); this is also why busybox `mv`/`rmdir` fail.

## Priority queue (details in the handover guide)

1. **H1** — full official disks, original author timeout, fresh boot, both RISC-V and LoongArch; save logs.
2. **H2** — finish glibc libctest with original 2400s timeout; use `/tmp/g15-iperf-disk.img` (currently only `/glibc/libctest_testcode.sh`) as x0 and top-level `disk.img` as x1 (or `/tmp/g15-p9-libctest-long-disk.img` for 1200s). See guide.
3. **H3** — iperf glibc flaky hang: reproduce with a freshly trimmed glibc-iperf disk; 90s outer timeout per trial; P5 logs in `tests/evidence/p5-rv-glibc-iperf-trials.tar.gz`.
4. **H4** — busybox remaining; **H5** — thread model; **H6** — EXT4 rename/rmdir + extent growth; **H7** — other official groups.

## Hard constraints

- Never modify official disks: always use `snapshot=on`; keep official images under `/home/s4ndw1ch/oscomp/tools/`.
- One QEMU at a time. Switch ARCH with `make -C src clean`/`make all`.
- Do not trust `autorun: done ... status=0` alone; read inner success/FAIL/timeout markers.
- Short-timeout diagnostic roots (`/tmp/g15-survey*.img`) and watchdog kills polluted later groups; do not use them as final pass/fail evidence.
- Do not claim unverified passes in docs/README.
- Save new evidence under `tests/evidence/`, update docs, commit, and push both GitLab and GitHub `main`/`master`.
