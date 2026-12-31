// SPDX-License-Identifier: BSD-2-Clause
//
// 可选 virtio-rng 启动期熵源：在 rng_init() 时读取 32 字节设备随机数混入 DRBG 种子。
// 官方 QEMU 布局没有 virtio-rng 时返回 0，DRBG 仍使用原来的启动期时钟/抖动种子。
// 测试命令可额外加：
//   RISC-V:    -device virtio-rng-device,bus=virtio-mmio-bus.2
//   LoongArch: -device virtio-rng-pci,disable-legacy=on
#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "virtio.h"

#ifdef ARCH_LOONGARCH
int virtio_rng_pci_init(void);
uint8 virtio_rng_pci_status(void);
void virtio_rng_pci_set_status(uint8);
uint64 virtio_rng_pci_features(void);
void virtio_rng_pci_set_features(uint64);
void virtio_rng_pci_select_queue(uint16);
uint16 virtio_rng_pci_queue_max(void);
void virtio_rng_pci_set_queue_num(uint16);
void virtio_rng_pci_set_queue_addr(uint64, uint64, uint64);
void virtio_rng_pci_set_ready(uint16);
void virtio_rng_pci_notify(uint16);
#endif

// desc/avail 在第一页，used 在第二页：同时满足 legacy v1 与 modern v2 布局。
static char rqmem[2 * PGSIZE] __attribute__((aligned(PGSIZE)));
static uchar rq_buf[64];

struct vrng_q {
  struct virtq_desc *desc;
  struct virtq_avail *avail;
  struct virtq_used *used;
};

static void
vrng_queue_init(void)
{
  int i;
  for (i = 0; i < 2 * PGSIZE; i++)
    rqmem[i] = 0;
}

#ifndef ARCH_LOONGARCH
static uint64 vrng_base;
static uint32 vrng_ver;

#define VR(off) (*(volatile uint32 *)(vrng_base + (off)))

static int
rv_rng_read(uchar *out, uint len)
{
  uint32 status = 0, qmax;
  uint32 reqlen = len > sizeof(rq_buf) ? (uint32)sizeof(rq_buf) : len;
  struct vrng_q q;

  for (int slot = 0; slot < 8; slot++) {
    uint64 base = VIRTIO0 + (uint64)slot * 0x1000;
    volatile uint32 *regs = (volatile uint32 *)base;
    if (regs[VIRTIO_MMIO_MAGIC_VALUE / 4] != 0x74726976)
      continue;
    if (regs[VIRTIO_MMIO_VERSION / 4] != 1 &&
        regs[VIRTIO_MMIO_VERSION / 4] != 2)
      continue;
    if (regs[VIRTIO_MMIO_DEVICE_ID / 4] != 4) // virtio-rng
      continue;
    if (regs[VIRTIO_MMIO_VENDOR_ID / 4] != 0x554d4551)
      continue;
    vrng_base = base;
    vrng_ver = regs[VIRTIO_MMIO_VERSION / 4];
    break;
  }
  if (vrng_base == 0)
    return 0;

  VR(VIRTIO_MMIO_STATUS) = 0;
  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  VR(VIRTIO_MMIO_STATUS) = status;
  status |= VIRTIO_CONFIG_S_DRIVER;
  VR(VIRTIO_MMIO_STATUS) = status;
  VR(VIRTIO_MMIO_DRIVER_FEATURES) = 0;
  if (vrng_ver == 2) {
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    VR(VIRTIO_MMIO_STATUS) = status;
    if (!(VR(VIRTIO_MMIO_STATUS) & VIRTIO_CONFIG_S_FEATURES_OK))
      return 0;
  }

  VR(VIRTIO_MMIO_QUEUE_SEL) = 0;
  qmax = VR(VIRTIO_MMIO_QUEUE_NUM_MAX);
  if (qmax < NUM)
    return 0;
  vrng_queue_init();
  q.desc = (struct virtq_desc *)rqmem;
  q.avail = (struct virtq_avail *)(rqmem + NUM * sizeof(struct virtq_desc));
  q.used = (struct virtq_used *)(rqmem + PGSIZE);
  if (vrng_ver == 1) {
    VR(VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;
    VR(VIRTIO_MMIO_QUEUE_ALIGN) = PGSIZE;
    VR(VIRTIO_MMIO_QUEUE_NUM) = NUM;
    VR(VIRTIO_MMIO_QUEUE_PFN) = (uint32)((uint64)rqmem >> 12);
  } else {
    VR(VIRTIO_MMIO_QUEUE_NUM) = NUM;
    VR(VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint32)(uint64)q.desc;
    VR(VIRTIO_MMIO_QUEUE_DESC_HIGH) = (uint32)((uint64)q.desc >> 32);
    VR(VIRTIO_MMIO_DRIVER_DESC_LOW) = (uint32)(uint64)q.avail;
    VR(VIRTIO_MMIO_DRIVER_DESC_HIGH) = (uint32)((uint64)q.avail >> 32);
    VR(VIRTIO_MMIO_DEVICE_DESC_LOW) = (uint32)(uint64)q.used;
    VR(VIRTIO_MMIO_DEVICE_DESC_HIGH) = (uint32)((uint64)q.used >> 32);
    VR(VIRTIO_MMIO_QUEUE_READY) = 1;
  }

  q.desc[0].addr = (uint64)rq_buf;
  q.desc[0].len = reqlen;
  q.desc[0].flags = VRING_DESC_F_WRITE;
  q.desc[0].next = 0;
  q.avail->flags = 0;
  q.avail->ring[0] = 0;
  q.avail->idx = 1;

  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  VR(VIRTIO_MMIO_STATUS) = status;
  VR(VIRTIO_MMIO_QUEUE_NOTIFY) = 0;

  for (int i = 0; i < 10000000; i++) {
    asm volatile("" ::: "memory");
    if (*(volatile uint16 *)&q.used->idx != 0)
      break;
  }
  asm volatile("" ::: "memory");
  if (q.used->idx == 0)
    return 0;
  {
    uint32 got = q.used->ring[0].len;
    if (got > reqlen || got == 0)
      got = reqlen;
    memmove(out, rq_buf, got);
    return (int)got;
  }
}
#else
static uint64
vrng_dma(void *p)
{
  return ((uint64)p) & ~DMWIN_MASK;
}

static int
la_rng_read(uchar *out, uint len)
{
  uint32 status = 0;
  uint16 qmax;
  uint32 reqlen = len > sizeof(rq_buf) ? (uint32)sizeof(rq_buf) : len;
  struct vrng_q q;

  if (virtio_rng_pci_init() < 0)
    return 0;
  virtio_rng_pci_set_status(0);
  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  virtio_rng_pci_set_status((uint8)status);
  status |= VIRTIO_CONFIG_S_DRIVER;
  virtio_rng_pci_set_status((uint8)status);
  virtio_rng_pci_set_features(0);
  status |= VIRTIO_CONFIG_S_FEATURES_OK;
  virtio_rng_pci_set_status((uint8)status);
  if (!(virtio_rng_pci_status() & VIRTIO_CONFIG_S_FEATURES_OK))
    return 0;

  virtio_rng_pci_select_queue(0);
  qmax = virtio_rng_pci_queue_max();
  if (qmax < NUM)
    return 0;
  vrng_queue_init();
  q.desc = (struct virtq_desc *)rqmem;
  q.avail = (struct virtq_avail *)(rqmem + NUM * sizeof(struct virtq_desc));
  q.used = (struct virtq_used *)(rqmem + PGSIZE);
  virtio_rng_pci_set_queue_num(NUM);
  virtio_rng_pci_set_queue_addr(vrng_dma(q.desc), vrng_dma(q.avail),
                                vrng_dma(q.used));
  virtio_rng_pci_set_ready(1);

  q.desc[0].addr = vrng_dma(rq_buf);
  q.desc[0].len = reqlen;
  q.desc[0].flags = VRING_DESC_F_WRITE;
  q.desc[0].next = 0;
  q.avail->flags = 0;
  q.avail->ring[0] = 0;
  q.avail->idx = 1;

  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  virtio_rng_pci_set_status((uint8)status);
  virtio_rng_pci_notify(0);

  for (int i = 0; i < 10000000; i++) {
    asm volatile("" ::: "memory");
    if (*(volatile uint16 *)&q.used->idx != 0)
      break;
  }
  asm volatile("" ::: "memory");
  if (q.used->idx == 0)
    return 0;
  {
    uint32 got = q.used->ring[0].len;
    if (got > reqlen || got == 0)
      got = reqlen;
    memmove(out, rq_buf, got);
    return (int)got;
  }
}
#endif

int
virtio_rng_read(uchar *out, uint len)
{
#ifdef ARCH_LOONGARCH
  return la_rng_read(out, len);
#else
  return rv_rng_read(out, len);
#endif
}
