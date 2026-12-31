# P28：可选 virtio-rng 启动期硬件熵源

日期：2026-12-31
基线：`f951421`（P27 之后）。

## 1. 目标

此前内核 ChaCha20 DRBG 的种子只来自启动期 `time/rdtime`、`ticks`、CPU 号与栈地址等，
在 QEMU 中熵有限，定位为演示级 CSPRNG。本轮增加**可选** `virtio-rng` 设备读取：
QEMU 命令行额外挂 virtio-rng 时，启动期读取 32 字节硬件随机数混入 DRBG 种子；
没有该设备时（官方评测布局）完全回退到原有计时种子，不影响任何既有测试。

## 2. 实现

### 2.1 驱动（`src/kernel/virtio_rng.c`）

- **RISC-V virtio-mmio**：扫描 `VIRTIO0 + slot*0x1000` 共 8 个槽，匹配
  vendor `0x554d4551`、device id `4`（virtio-rng）；同时支持 legacy v1 与 modern v2
  队列初始化（`-global virtio-mmio.force-legacy=false` 时为 v2）。
- **LoongArch virtio-pci**：新增
  `src/kernel/arch/loongarch/virtio_rng_pci.c`（按既有 `virtio_net_pci.c` 的 PCIe
  BAR/能力解析模板，设备号改为 modern virtio-rng `0x1044`，MMIO 区域偏移
  `+0x200000` 避开 block/net 驱动），导出 `virtio_rng_pci_*` 接口。
- 队列：queue 0、8 项描述符；desc/avail 位于第一页、used 位于第二页的静态 8 KiB
  BSS 缓冲（同时满足 v1/v2 布局）；提交 1 个可写描述符（32 字节），notify 后轮询
  `used->idx`（有限自旋防挂死），拷贝设备写入的随机字节；超时/无设备返回 0。

### 2.2 DRBG 集成（`src/kernel/rng.c`）

- `rng_init()` 在生成计时种子后调用 `virtio_rng_read(hw, 32)`；
- 成功读到 32 字节则 `seed[i] ^= hw[i]` 混入种子，并打印
  `rng: seeded from virtio-rng`；
- 读失败（无设备）静默回退原计时种子路径；
- 原 ChaCha20 DRBG（每次请求后重键、自旋锁保护）不变，`/dev/urandom`、
  `getrandom`、TCP ISS 继续使用该 DRBG。

### 2.3 构建

`src/Makefile`：
- `COMMON_OBJS` 增加 `$K/virtio_rng.o`；
- LoongArch `ARCH_OBJS` 增加 `$K/arch/loongarch/virtio_rng_pci.o`。

## 3. 使用方式（可选）

在原有 QEMU 命令上追加：

```sh
# RISC-V（默认 legacy mmio 即可；加 -global virtio-mmio.force-legacy=false 走 modern v2）
-device virtio-rng-device,bus=virtio-mmio-bus.2

# LoongArch
-device virtio-rng-pci,disable-legacy=on
```

不加设备时行为与之前完全一致。

## 4. 验证

| 场景 | 结果 |
| --- | --- |
| RISC-V + virtio-rng（legacy v1） | 启动日志 `rng: seeded from virtio-rng`；`sectest` 7/7 PASS |
| RISC-V + virtio-rng（modern v2，`force-legacy=false`） | 启动日志 `rng: seeded from virtio-rng`；`ksectest` 4/4 PASS |
| LoongArch + virtio-rng-pci（disable-legacy=on） | 启动日志 `rng: seeded from virtio-rng`；`ksectest` 4/4 PASS |
| RISC-V 无 virtio-rng（官方布局） | 不打印 seeded 行；`nettest2` 4/4 PASS |
| 官方裁剪盘 iperf+netperf（无 virtio-rng） | RV 22/22 success（147 s）、LA 22/22 success（203 s），autorun 完成，panic 0 |
| 宿主机 `host_test` | 112/112 passed（加密算法代码未改） |
| `make all` | 返回 0 |

证据：`tests/evidence/p28-*`。

## 5. 限制（如实说明）

- 官方 QEMU 布局没有 virtio-rng 设备，默认仍使用计时种子（演示级）；
- 当前只在启动期读取一次 32 字节；没有中断驱动的持续补种/重键（可后续加定时 reseed）；
- LoongArch 驱动只支持 modern PCI（`disable-legacy=on`），未写 legacy I/O 路径；
- RISC-V 队列轮询为有限自旋；若设备响应慢超时则回退计时种子。

## 6. 变更文件

- 新增：`src/kernel/virtio_rng.c`、`src/kernel/arch/loongarch/virtio_rng_pci.c`
- 修改：`src/kernel/rng.c`、`src/Makefile`、README
- 文档/证据：`docs/proj6/P28-virtio-rng启动熵源.md`、`tests/evidence/p28-*`
