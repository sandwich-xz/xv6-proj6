#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause
# 在宿主机（Ubuntu 24.04 / gcc）编译并运行 libsec 自测。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
CC="${CC:-gcc}"
OUT="${TMPDIR:-/tmp}/sec_host_test"

"$CC" -O2 -Wall -Wextra -I src -o "$OUT" \
  tests/crypto/host_test.c \
  src/user/libsec/sm3.c \
  src/user/libsec/sm4.c \
  src/user/libsec/sm2.c \
  src/user/libsec/sha256.c \
  src/user/libsec/aes.c \
  src/user/libsec/chacha20.c \
  src/user/libsec/sec.c

"$OUT"
