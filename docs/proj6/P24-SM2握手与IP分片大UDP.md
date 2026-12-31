# P24：SM2 握手套件与 IPv4 分片/大 UDP

日期：2026-12-30
基线：`8acc50c`（P23 之后）。P22 的 PSK 套件保留，新增 SM2 套件；网络层补 IPv4 分片/重组。

## 1. SM2 算法库（`src/user/libsec/sm2.c`）

实现内容（GM/T 0003 / GB/T 32918 曲线参数）：

- 256 位整数与两个模数（p、n）的 Montgomery 乘法；纯 uint32 limb，不依赖 libc 或 `__int128`。
- SM2 曲线 Jacobian 点运算（倍点、点加）、二进制标量乘；a = p-3 优化倍点。
- 公钥推导 `sm2_pub_from_priv`（未压缩 65 字节：`0x04||X||Y`）。
- 种子派生密钥对 `sm2_keygen_from_seed`（`SM3("xv6-sm2-key"||seed)`，规范化到 [1,n-1]）。
- SM2 签名/验签 `sm2_sign` / `sm2_verify`：
  - 默认 ID `"1234567812345678"`，ZA = SM3(ENTL||ID||a||b||Gx||Gy||Px||Py)，e = SM3(ZA||M)；
  - 签名随机性：`k = HMAC-SM3(rand32, e||ctr) mod (n-1) + 1`，由调用方提供 32 字节随机数；
  - s = (1+d)^{-1}·(k − r·d) mod n。
- SM2 曲线 ECDH `sm2_ecdh`：shared = x(priv·peer_pub)，32 字节大端。
- 公钥点校验：前缀 0x04、x/y < p、在曲线上、非 (0,0)。

测试向量（`tests/crypto/host_test.c`，参考实现为 Python `gmssl`）：

- GM/T 签名示例私钥 `3945...c5b8` → 公钥 `09f9...ad13/ccea...ad13`；
- `seed=00..1f` 的 keygen 私钥/公钥常量；
- `priv=3945...` + `msg="message digest"` + `rand=00..1f` 的确定性签名
  `d09e...2a00 3ac2...315d` 与 gmssl 用同一 k 生成的签名逐字节一致；
- 篡改消息/签名/公钥、非法公钥点均拒绝；
- ECDH 两侧公钥与共享 x 坐标 `50c3...bb59` 与 gmssl 一致。

**限制（如实说明）**：非常时间实现，存在侧信道风险；未实现 SM2 加密（C1C2C3）与
GM/T 0003.3 完整双向密钥交换协议；没有证书/ASN.1，不是完整 TLCP/TLS。

## 2. SM2 握手套件（`sec.c`，suite `0xe002`）

保留原 PSK 套件 `0xe001`；新增 `sec_handshake_client_sm2` / `sec_handshake_server_sm2`：

```
CH (103B): version(1) suite(2)=0xe002 client_random(32) client_eph_pub(65)
SH (167B): version(1) suite(2) server_random(32) server_eph_pub(65) server_sig(64)
CF  (67B): client_sig(64)

- 静态身份：双方各自持有 SM2 私钥并预置对端静态公钥（无证书）。
- 临时密钥：eph_seed = HMAC-SM3(random, "xv6-sm2-eph") → sm2_keygen_from_seed。
- 服务端签名：SM2-Sign(server_static_priv, CH || SH 前缀 206B)，客户端用 server_static_pub 验签。
- 客户端签名：SM2-Sign(client_static_priv, CH || SH 完整 270B)，服务端用 client_static_pub 验签。
- shared = ECDH(client_eph_priv, server_eph_pub) = ECDH(server_eph_priv, client_eph_pub)。
- THS = SM3(CH||SH)；OKM = HKDF-SM3(salt=client_random||server_random,
  IKM=shared, info="xv6-sec-v2"||THS, 104B) → 与 PSK 套件相同的 c2s/s2c 密钥/IV/确认密钥布局。
- 记录层完全复用 P22 的 SM4-GCM 记录层与 close_notify。
```

安全性质：

- 双向身份认证（静态 SM2 签名，篡改握手或错误公钥均失败）；
- 前向保密（每次会话临时 SM2 曲线 ECDH）；
- 记录层机密性/完整性/重放保护沿用 P22 已验证实现。

演示程序：

- `secclient` / `secserver` 默认使用 SM2 套件；加 `-p` 或 `-k <64 hex>` 使用 PSK 套件。
- 演示身份由 `sec_demo_sm2_identity()` 从固定标签派生（仅用于本地演示）；真实部署需
  替换为独立密钥并通过可信渠道预置对端公钥。
- `sectest` 扩展为 5 项：urandom、PSK 正例、PSK 错密钥、SM2 正例、SM2 错服务端公钥。

## 3. IPv4 分片/重组与大 UDP

### 3.1 发送分片（`ip.c`）

- `ip_send()` 对载荷按 1480 字节（8 字节对齐）切分，构造带相同 IP ID 的 IPv4 分片：
  非末片置 MF(0x2000)，偏移按 8 字节单位写入 flags/offset 字段；
- 单帧路径（<=1500 字节 IP 报文）行为与之前一致；
- 仍保留冷 ARP 待发队列（按分片逐片入队）。

### 3.2 接收重组（`ip.c`）

- 新增 4 个重组槽位：按 (src, dst, id, proto) 匹配，最多缓存 `IP_REASM_MAX=4096`
  字节的 IP 载荷（从传输层头开始），每 8 字节块一位标记已收到的块；
- 收到最后一片（MF=0）确定总长度；按块统计已覆盖字节数，达到总长度后构造 20 字节
  IPv4 头并交 `ip_dispatch_payload()`（ICMP/TCP/UDP 与普通包同一路径）；
- 校验：偏移 8 字节对齐、非末片长度 8 字节对齐、范围不超过 4096-20；
- 超时槽位（`ticks` 差 >100）可被新分片复用；
- 全局 `ip_reasm_lock` 保护重组表。

### 3.3 上限与系统调用

- 最大完整 IP 报文 4096 字节，即 **UDP 载荷上限 4068 字节**（`UDP_MAX_PAYLOAD`）；
- `udp_send` 缓冲扩为 `IP_REASM_MAX`，允许 UDP 载荷至 4068；
- `sys_sendto`/`sys_recvfrom` 缓冲扩为 4096，`sendto` 成功返回发送字节数（Linux/POSIX 语义，之前返回 0）；
- `sock_write`/`sock_read`、Linux ABI `L_sendto`/`L_recvfrom` 缓冲同步扩为 4096；
- `udp_input`/`sock_deliver` 单页 mbuf 可容纳 <=4068 字节（`struct mbuf` 页内偏移后仍有约 4076 字节）。

**限制**：>4068 字节 UDP 报文仍不支持；未实现 IP 选项、路径 MTU 发现、分片攻击防护
（如重叠分片策略只做基本校验）。

## 4. 验证

### 4.1 宿主机（`tests/crypto/run_host_tests.sh`）

- SM3/SM4/SM4-GCM/HMAC/HKDF 原 58 项 + SM2 19 项 + SM2 握手 2 项 = **79/79 passed**；
- 日志：`tests/evidence/p24-host-crypto-tests.log`。

### 4.2 xv6 QEMU

| 测试 | RISC-V | LoongArch |
| --- | --- | --- |
| `sectest`（urandom、PSK 正/反、SM2 正/反） | 5/5 | 5/5 |
| `nettest2`（TCP 两轮同端口、EOF、UDP 1472/4000/4068 环回、冷 ARP） | 4/4 | 4/4 |
| 宿主机↔guest UDP 回显（1458/1459/1472/2000/4068） | 5/5 | 5/5 |
| 官方裁剪盘 iperf+netperf（musl+glibc） | 22/22 success，autorun 完成（138 s） | 22/22 success，autorun 完成（196 s） |
| `make all` | 返回 0 | 返回 0 |

- `secserver &` + `secclient` 双架构均输出
  `handshake ok (SM2-ECDHE, SM4-GCM/SM3)`、24 字节请求与 30 字节回显、`close_notify ok`。
- 证据：`tests/evidence/p24-*`。
- **未重跑**：完整 4 GB 官方盘 24 组；LTP/libctest/lmbench 等非网络组仍以 P18–P21 为准。
- 说明：LoongArch 曾出现一次早期启动卡死（未到 init），重试即通过；与既有文档中
  LA 偶发启动卡死现象一致，非 P24 引入的用户态 panic。

## 5. 仍待完成 / 已知边界

- 内核安全 socket（P25 通过 `socksec` 系统调用实现，见 P25 文档）：在此之前 TCP 之上的
  国密通道由用户态 `libsec` 提供，需要程序选用的 `secclient`/`secserver`/`sectest`；
  普通 socket 与 iperf/netperf 仍是明文。
- RNG 仍无 virtio-rng 熵源（QEMU 官方布局未提供设备），为演示级 ChaCha20 DRBG。
- SM2 未做常时间与侧信道防护；无证书/PKI；SM2 加密/解密已在 P26 实现；
  完整 GM/T 0003.3 双向密钥交换仍未实现（当前使用 ECDHE+签名）。
- TCP 仍为停等、不支持乱序重组/窗口/拥塞控制；UDP 最大 4068 字节。

## 6. 变更文件

- `src/user/libsec/{sm2.c,sec.h,sec.c}`
- `src/user/{sec_common.c,sec_user.h,secclient.c,secserver.c,sectest.c,nettest2.c}`
- `src/kernel/{ip.c,net.h,sysnet.c,socket.c,udp.c,syslinux.c}`
- `src/Makefile`
- `tests/crypto/{host_test.c,run_host_tests.sh}`
- `tests/evidence/p24-*`、本文档
