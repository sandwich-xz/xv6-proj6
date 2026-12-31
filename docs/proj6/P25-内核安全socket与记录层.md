# P25：内核安全 socket（socksec）与内核记录层

日期：2026-12-30
基线：`6279716`（P24 之后）。

## 1. 目标与总体设计

P22/P24 的国密通道在用户态 `libsec` 中完成握手和记录层；P25 将**记录层下沉到内核
TCP socket**：用户态完成 SM2-ECDHE（或 PSK）握手后，把派生出的流量密钥通过新系统调用
`socksec` 装入内核；之后普通的 `read()`/`write()` 自动在 TCP 之上做 SM4-GCM 记录层
加解密，应用无需自己拼记录。普通未启用 `socksec` 的 socket 路径完全不变。

分工：

- 握手仍在用户态完成（SM2 大数运算/签名/ECDH 不在内核中断路径或持锁路径执行）。
- 内核只负责记录层：每方向 SM4-GCM 密钥/IV/序号、记录封装/解析、认证/解密/重放保护。
- 记录格式与用户态 `libsec` 完全兼容：
  `type(1) | version(1) | len(2, BE) | ciphertext[len] | tag(16)`，
  AAD = 4 字节记录头，nonce = `iv[4] || seq[8]`（大端 64 位序号）。

## 2. 接口

### 2.1 系统调用

- 新增原生系统调用号 `SYS_socksec = 34`：
  `int socksec(int fd, void *params, int len);`
- `params` 为 40 字节（`len` 必须等于 40）：

```c
struct socksec_params {
  uchar txkey[16]; // 本端发送方向 SM4 密钥
  uchar rxkey[16]; // 本端接收方向 SM4 密钥
  uchar txiv[4];   // 发送 nonce 前缀
  uchar rxiv[4];   // 接收 nonce 前缀
};
```

- 只允许已连接（`tcb != 0`）的 TCP socket；每 socket 只能安装一次；失败返回 -1。
- 程序的典型流程（`ksectest.c` 即此模式）：

```c
connect(fd, ...) / accept(...)
sec_handshake_client_sm2(...)   // 或 sec_handshake_server_sm2 / PSK 握手
// 用 sec_chan.tx.key / sec_chan.rx.key / tx.iv / rx.iv 填 40 字节 params
socksec(fd, &params, sizeof(params));
write(fd, plaintext, len);      // 内核自动加密成记录
read(fd, buf, sizeof(buf));     // 内核自动解密记录返回明文
```

### 2.2 内核实现

- `src/kernel/ksm4.c`：`#include "../user/libsec/sm4.c"`，把无 libc 依赖的 SM4-GCM
  直接编译进内核，向内核导出 `sm4_gcm_encrypt/decrypt`（`ksm4.h` 声明）。
- `src/kernel/socket.c`：
  - `struct sock` 新增 `struct socksec *sec`；
  - 每个已启用 socket 用一页 `kalloc()` 分配 `struct socksec`（约 2.2 KiB，含
    双向密钥/IV/序号、1044B 收/发记录缓冲与接收状态），`sock_free()` 释放；
  - `sock_sec_enable()`：校验参数、分配状态、拷贝密钥，挂到 `s->sec`；
  - `sock_sec_write()`：按最多 960 字节明文分块（记录长 4+960+16=980 ≤ TCP MSS 1000，
    单段即可发出完整记录），生成头部、计算 GCM、`tcp_send()`，成功后递增 `txseq`；
  - `sock_sec_read()`：从 `tcp_recv()` 累积记录字节；校验记录头（version=1、
    type ∈ {1,2}、len ≤ 1024）；收齐后先 `sm4_gcm_decrypt()`（认证失败返回 -1，
    **不**返回明文也不推进 `rxseq`），成功递增 `rxseq`；支持用户缓冲区小于记录时的
    分批交付；`type=2`（close_notify，len=0）返回 0；TCP 正常 EOF 且无半条记录时
    返回 0，半条记录截断返回 -1；
  - `sock_read()`/`sock_write()` 在 `s->sec != 0` 时走上述安全路径，否则保持原逻辑；
  - `sock_reset()` 清空 `sec`；`sock_free()` 释放 `sec` 页（先保存/释放顺序在
    `s->lock` 内）。
- `src/kernel/sysnet.c`：`sys_socksec()` 解析 fd/用户指针/len，`copyin` 40 字节后调用
  `sock_sec_enable()`。
- 系统调用登记：`syscall.h`（`SYS_socksec 34`）、`syscall.c`、`defs.h`、
  `user/usys.pl`、`user/user.h`。

### 2.3 安全性质

- 记录机密性与完整性：SM4-GCM（96-bit nonce、128-bit tag），AAD 绑定记录头；
- 重放/重排保护：每方向 64 位严格递增序号，nonce 与 AAD 绑定；认证失败不推进序号；
- 与用户态 `libsec` 记录层**线协议一致**，可互操作；
- 握手认证/密钥派生仍由 P24 的 SM2-ECDHE 或 P22 的 PSK 套件完成。

### 2.4 限制（如实说明）

- 内核安全 socket 初始版本不发送 close_notify；P26 已改为 `sock_free()` 尽力发送
  close_notify 记录，对端 `sock_sec_read()` 返回 0；
- 不支持 rekey/重协商；一次 `socksec` 安装后密钥固定到 socket 关闭；
- 并发同一 socket 多线程读写未加额外同步（xv6 原生进程单线程使用；接收状态在
  `s->sec` 中按调用顺序访问）；
- 握手仍在用户态，内核不解析 SM2/X.509；
- 普通 socket、UDP、官方 iperf/netperf 仍走明文路径（默认不变）。

## 3. 验证

### 3.1 新增 `src/user/ksectest.c`

1. **正例**：父/子进程经 TCP 握手（SM2-ECDHE）→ 双方 `socksec` 装入密钥 →
   子进程 `write("kernel-secure-hello")`（明文接口）→ 父进程内核解密 `read` 得到明文
   并回显 `"pong: kernel-secure-hello"` → 子进程解密读取；退出码校验。
2. **反例**：客户端流量密钥 `txkey[0]` 翻转 1 位后 `socksec`；服务端内核
   `read()` 认证失败返回负数，双方按预期失败。

### 3.2 结果

| 测试 | RISC-V | LoongArch |
| --- | --- | --- |
| 宿主机 libsec 测试（含 SM2 向量/握手） | — | — |
| `ksectest` | **2/2 PASS** | **2/2 PASS** |
| `sectest`（urandom/PSK/SM2） | 5/5 PASS | 5/5 PASS |
| `nettest2`（P23/P24 回归） | 4/4 PASS | 4/4 PASS |
| 官方裁剪盘 iperf+netperf（musl+glibc） | 22/22 success，autorun 完成（142 s） | 22/22 success，autorun 完成（195 s） |
| `make all` | 返回 0 | 返回 0 |
| 宿主机 `host_test` | 79/79 passed | — |

- 官方裁剪盘日志中 `panic` 0 行；`autorun: all test scripts finished`。
- 证据：`tests/evidence/p25-*`（`p25-rv-ksectest-sectest.log`、
  `p25-la-ksectest-sectest.log`、`p25-trim-*-iperf-netperf.log`、
  `p25-host-crypto-tests.log`）。
- **未重跑**完整 4 GB 官方盘 24 组；非网络组结果仍以 P18–P21 为准。

## 4. 复现

```sh
cd ~/oscomp/proj6
make all
# RISC-V（top-level kernel-rv + disk.img）启动后在 xv6 shell：
#   ksectest
#   sectest
#   nettest2
# LoongArch 同理（kernel-la + disk-la.img）。
# 官方裁剪盘 iperf+netperf 命令见 P24/P23 文档与 tests/evidence 日志。
```

## 5. 变更文件

- 新增：`src/kernel/ksm4.c`、`src/kernel/ksm4.h`、`src/user/ksectest.c`
- 修改：`src/kernel/socket.c`、`socket.h`、`sysnet.c`、`syscall.h`、`syscall.c`、
  `defs.h`、`src/user/usys.pl`、`user.h`、`src/Makefile`
- 文档/证据：本文档、`tests/evidence/p25-*`、README 更新
