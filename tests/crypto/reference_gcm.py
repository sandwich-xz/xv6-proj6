#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""独立的 SM4-GCM 参考实现（用 OpenSSL 的 SM4-ECB 作分组加密），
用于生成 tests/crypto/host_test.c 中多长度边界向量：
  key   = 000102030405060708090a0b0c0d0e0f
  nonce = 0f0e0d0c0b0a090807060504
  aad   = "abc"
  pt[i] = (7*i + 1) & 0xff, len in {0,5,16,31,60,100}

需要本机安装 openssl（3.x，支持 -sm4-ecb）。
"""
import subprocess

KEY = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
NONCE = bytes.fromhex("0f0e0d0c0b0a090807060504")
AAD = b"abc"


def sm4_ecb(block):
    p = subprocess.run(
        ["openssl", "enc", "-sm4-ecb", "-K", KEY.hex(), "-nopad", "-nosalt"],
        input=block, capture_output=True, check=True)
    return p.stdout


def gf_mul(x, y):
    z = 0
    v = int.from_bytes(y, "big")
    xi = int.from_bytes(x, "big")
    for i in range(128):
        if (xi >> (127 - i)) & 1:
            z ^= v
        lsb = v & 1
        v >>= 1
        if lsb:
            v ^= 0xE1 << 120
    return z.to_bytes(16, "big")


def ghash(h, a, c):
    y = b"\0" * 16
    for data in (a, c):
        for off in range(0, len(data), 16):
            blk = (data[off:off + 16] + b"\0" * 16)[:16]
            y = gf_mul(bytes(x ^ z for x, z in zip(y, blk)), h)
    lb = (len(a) * 8).to_bytes(8, "big") + (len(c) * 8).to_bytes(8, "big")
    return gf_mul(bytes(x ^ z for x, z in zip(y, lb)), h)


def gcm(pt):
    h = sm4_ecb(b"\0" * 16)
    j0 = NONCE + b"\0\0\0\1"
    ctr = j0
    ct = b""
    for off in range(0, len(pt), 16):
        n = (int.from_bytes(ctr[12:], "big") + 1) & 0xFFFFFFFF
        ctr = ctr[:12] + n.to_bytes(4, "big")
        s = sm4_ecb(ctr)
        chunk = pt[off:off + 16]
        ct += bytes(x ^ y for x, y in zip(chunk, s))
    tag = bytes(x ^ y for x, y in zip(ghash(h, AAD, ct), sm4_ecb(j0)))
    return ct, tag


if __name__ == "__main__":
    for n in (0, 5, 16, 31, 60, 100):
        pt = bytes((i * 7 + 1) & 0xFF for i in range(n))
        ct, tag = gcm(pt)
        print(f"LEN{n} ct {ct.hex() or '-'}")
        print(f"LEN{n} tag {tag.hex()}")
