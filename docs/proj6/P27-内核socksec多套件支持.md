# P27：内核 socksec 支持 AES-128-GCM / ChaCha20-Poly1305 套件

日期：2026-12-31
基线：`82e70aa`（P26 之后）。

## 1. 内容

P25 的内核安全 socket 只支持 SM4-GCM。P27 把内核记录层扩展到用户态已经实现的
三种 AEAD，使 P26 的 AES-128-GCM/SHA-256 与 ChaCha20-Poly1305/SHA-256 套件也能
通过 `socksec` 下沉到内核 `read`/`write`。

### 1.1 内核算法

- `src/kernel/ksm4.c` 现在 include 三份纯 C 用户态实现：
  - `user/libsec/sm4.c`（SM4-GCM）
  - `user/libsec/aes.c`（AES-128-GCM）
  - `user/libsec/chacha20.c`（ChaCha20-Poly1305）
- `src/kernel/ksm4.h` 声明三种 AEAD 的 encrypt/decrypt 入口。

### 1.2 socksec 参数格式

`sys_socksec` / `sock_sec_enable` 兼容两种长度：

- **40 字节（旧）**：`txkey[16] || rxkey[16] || txiv[4] || rxiv[4]`，等价于 SM4-GCM；
- **76 字节（新）**：

```c
struct socksec_params2 {
  uint32 cipher;   // 小端：0=SM4-GCM, 1=AES-128-GCM, 2=ChaCha20-Poly1305
  uchar txkey[32];
  uchar rxkey[32];
  uchar txiv[4];
  uchar rxiv[4];
};
```

- `struct socksec` 密钥槽扩为 32 字节（AES 使用前 16 字节，ChaCha 使用全部 32 字节），
  新增 `cipher` 字段；
- `sock_sec_write/read` 通过 `ksec_aead_encrypt/decrypt` 按 `cipher` 分派三种算法；
  记录头、nonce=`iv||seq`、AAD、序号、1024B 明文上限与之前一致；
- `sock_free()` 的 close_notify 也按 `cipher` 加密发送，支持三种套件；
- 其他路径（普通 socket、UDP、未 attach 的 socket）不变。

### 1.3 ksectest 扩展

`src/user/ksectest.c` 增加：

- `struct socksec_params2` 与 `fill_params2()`；
- `run_pair_intl(port, suite, cipher)`：PSK 国际套件握手 → 76 字节 `socksec` 装入 →
  明文 `write`/`read` 回显 → 对端 close_notify 读到 0；
- 测试项扩展为 4 项：
  1. SM2-ECDHE + SM4-GCM 内核 socksec 回显
  2. 错流量密钥被内核拒绝
  3. PSK + AES-128-GCM/SHA-256 内核 socksec 回显
  4. PSK + ChaCha20-Poly1305/SHA-256 内核 socksec 回显

## 2. 验证

| 测试 | RISC-V | LoongArch |
| --- | --- | --- |
| 宿主机 `host_test` | 112/112 passed | — |
| `ksectest` | **4/4 PASS** | **4/4 PASS** |
| 官方裁剪盘 iperf+netperf（musl+glibc） | 22/22 success，autorun 完成，139 s，panic 0 | 22/22 success，autorun 完成，187 s，panic 0 |
| `make all` | 返回 0 | 返回 0 |

证据：`tests/evidence/p27-host-crypto-tests.log`、`p27-rv-ksectest.log`、
`p27-la-ksectest.log`、`p27-trim-rv-iperf-netperf.log`、`p27-trim-la-iperf-netperf.log`。

## 3. 仍未实现（剩余项）

- `virtio-rng`/硬件熵源：QEMU 官方布局无该设备，内核 DRBG 仍用启动期时钟/节拍等种子
  （演示级）；需要可在 QEMU 命令行加设备并实现独立驱动才有意义的硬件熵。
- SM2 常时间/抗侧信道加固未做。
- 完整 GM/T 0003.3 双向密钥交换协议未实现（当前 SM2-ECDHE + 双向签名）。
- 完整 TLCP/TLS 证书/ASN.1/PKI 未实现；静态身份仍为预置演示密钥。
- 内核 `socksec` 仍不支持 rekey/重协商；仅对显式调用 `socksec` 的 TCP socket 生效。
- UDP 仍限制 4068 B；未重跑完整 4 GB 官方盘 24 组。

## 4. 变更文件

- 修改：`src/kernel/ksm4.c`、`src/kernel/ksm4.h`、`src/kernel/socket.c`、
  `src/kernel/socket.h`、`src/kernel/sysnet.c`、`src/user/ksectest.c`、README
- 新增：`docs/proj6/P27-内核socksec多套件支持.md`、`tests/evidence/p27-*`
