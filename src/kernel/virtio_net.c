// SPDX-License-Identifier: BSD-2-Clause
//
// virtio-net 驱动。队列、描述符环、收发逻辑两个架构共用，
// 只在"怎么碰到设备寄存器"这一层分叉：
//   RISC-V  = virtio-mmio（0x10002000）
//   LoongArch = virtio-pci（capability 定位，见 virtio_net_pci.c）
#include "types.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "memlayout.h"
#include "virtio.h"
#include "netdev.h"
#include "net.h"

#ifdef ARCH_LOONGARCH
int virtio_net_pci_init(void);
uint8 virtio_net_pci_status(void);
void virtio_net_pci_set_status(uint8);
uint64 virtio_net_pci_features(void);
void virtio_net_pci_set_features(uint64);
void virtio_net_pci_select_queue(uint16);
uint16 virtio_net_pci_queue_max(void);
void virtio_net_pci_set_queue_num(uint16);
void virtio_net_pci_set_queue_addr(uint64, uint64, uint64);
void virtio_net_pci_set_ready(uint16);
void virtio_net_pci_notify(uint16);
uint8 virtio_net_pci_isr(void);
void virtio_net_pci_dump(void);
static uint32 net_version = 2;
#else
static uint64 net_base;
static uint32 net_version;
#define R(r) ((volatile uint32 *)(net_base + (r)))
static char netqmem[2][2 * PGSIZE] __attribute__((aligned(PGSIZE)));
#endif

#define VIRTIO_NET_F_MRG_RXBUF 15
#define RX_BUFSZ 2048
#ifdef ARCH_LOONGARCH
#define HDR_LEN 12
#else
#define HDR_LEN 10
#endif

struct vq {
  struct virtq_desc *desc;
  struct virtq_avail *avail;
  struct virtq_used *used;
  uint16 last_used;
  uint16 num;
};

static struct vq rxq, txq;
static uchar *rxbuf[NUM];
static uchar *txbuf;
static struct netdev netdev;
static int net_ready;
static int seen_frame;
static struct spinlock netlock;

// DMA buffers in BSS (not kalloc): keeps device-visible addresses low.
static struct virtq_desc rxdesc[NUM], txdesc[NUM];
static struct virtq_avail rxavail, txavail;
static struct virtq_used rxused, txused;
static uchar rxbuffers[NUM][RX_BUFSZ];
static uchar txbuffer[NET_PKT_MAX + 16]; // 完整以太网帧 + virtio-net 头

static uint64
vaddr_dma(void *p)
{
#ifdef ARCH_LOONGARCH
  return ((uint64)p) & ~DMWIN_MASK;
#else
  return (uint64)p;
#endif
}

static uint8
vn_status(void)
{
#ifdef ARCH_LOONGARCH
  return virtio_net_pci_status();
#else
  return *R(VIRTIO_MMIO_STATUS);
#endif
}

static void
vn_set_status(uint8 s)
{
#ifdef ARCH_LOONGARCH
  virtio_net_pci_set_status(s);
#else
  *R(VIRTIO_MMIO_STATUS) = s;
#endif
}

static uint64
vn_features(void)
{
#ifdef ARCH_LOONGARCH
  return virtio_net_pci_features();
#else
  return *R(VIRTIO_MMIO_DEVICE_FEATURES);
#endif
}

static void
vn_set_features(uint64 f)
{
#ifdef ARCH_LOONGARCH
  virtio_net_pci_set_features(f);
#else
  *R(VIRTIO_MMIO_DRIVER_FEATURES) = (uint32)f;
#endif
}

static uint16
vn_queue_max(void)
{
#ifdef ARCH_LOONGARCH
  return virtio_net_pci_queue_max();
#else
  return *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
#endif
}

static void
vn_setup_queue(uint16 q, struct vq *v, uint16 num)
{
#ifdef ARCH_LOONGARCH
  virtio_net_pci_select_queue(q);
  virtio_net_pci_set_queue_num(num);
  virtio_net_pci_set_queue_addr(vaddr_dma(v->desc), vaddr_dma(v->avail),
                                vaddr_dma(v->used));
  virtio_net_pci_set_ready(1);
#else
  *R(VIRTIO_MMIO_QUEUE_SEL) = q;
  if(net_version == 1){
    *R(VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;
    *R(VIRTIO_MMIO_QUEUE_ALIGN) = PGSIZE;
    *R(VIRTIO_MMIO_QUEUE_NUM) = num;
    *R(VIRTIO_MMIO_QUEUE_PFN) = vaddr_dma(v->desc) >> 12;
  } else {
    *R(VIRTIO_MMIO_QUEUE_NUM) = num;
    *R(VIRTIO_MMIO_QUEUE_DESC_LOW) = vaddr_dma(v->desc);
    *R(VIRTIO_MMIO_QUEUE_DESC_HIGH) = vaddr_dma(v->desc) >> 32;
    *R(VIRTIO_MMIO_DRIVER_DESC_LOW) = vaddr_dma(v->avail);
    *R(VIRTIO_MMIO_DRIVER_DESC_HIGH) = vaddr_dma(v->avail) >> 32;
    *R(VIRTIO_MMIO_DEVICE_DESC_LOW) = vaddr_dma(v->used);
    *R(VIRTIO_MMIO_DEVICE_DESC_HIGH) = vaddr_dma(v->used) >> 32;
    *R(VIRTIO_MMIO_QUEUE_READY) = 1;
  }
#endif
  v->num = num;
  v->last_used = 0;
}

static void
vn_notify(uint16 q)
{
#ifdef ARCH_LOONGARCH
  virtio_net_pci_notify(q);
#else
  *R(VIRTIO_MMIO_QUEUE_NOTIFY) = q;
#endif
}

static void
rx_post(uint16 id)
{
  rxq.desc[id].addr = vaddr_dma(rxbuf[id]);
  rxq.desc[id].len = RX_BUFSZ;
  rxq.desc[id].flags = VRING_DESC_F_WRITE;
  rxq.desc[id].next = 0;
  rxq.avail->ring[rxq.avail->idx % NUM] = id;
  rxq.avail->idx++;
}

static int
net_transmit(struct netdev *dev, uchar *pkt, uint len)
{
  int i;

  (void)dev;
  // len 是完整以太网帧（含 14B 头），上限是 NET_PKT_MAX(1514)，不是 IP MTU。
  if (len > NET_PKT_MAX)
    return -1;

  acquire(&netlock);
  memset(txbuf, 0, HDR_LEN);
  memmove(txbuf + HDR_LEN, pkt, len);

  txq.desc[0].addr = vaddr_dma(txbuf);
  txq.desc[0].len = len + HDR_LEN;
  txq.desc[0].flags = 0;
  txq.desc[0].next = 0;

  txq.avail->ring[txq.avail->idx % NUM] = 0;
  txq.avail->idx++;
  vn_notify(1);

  for (i = 0; i < 1000000; i++) {
    if (*(volatile uint16 *)&txq.used->idx != txq.last_used) {
      txq.last_used++;
      release(&netlock);
      return 0;
    }
  }
  printf("net: tx timeout used=%d last=%d\n", txq.used->idx, txq.last_used);
  release(&netlock);
  return -1;
}

static void
net_rx_scan(void)
{
  int reposted = 0;

  while (*(volatile uint16 *)&rxq.used->idx != rxq.last_used) {
    struct virtq_used_elem e = rxq.used->ring[rxq.last_used % NUM];
    uint16 id = e.id;
    uint32 len = e.len;

    rxq.last_used++;

    if (len > HDR_LEN && id < NUM) {
      if (!seen_frame) {
        seen_frame = 1;
        printf("net: first frame %d bytes\n", len - HDR_LEN);
      }
      netdev_input(rxbuf[id] + HDR_LEN, len - HDR_LEN);
    }
    rx_post(id);
    reposted = 1;
  }
  if (reposted)
    vn_notify(0);
}

void
virtio_net_intr(void)
{
#ifndef ARCH_LOONGARCH
  if (net_base == 0)
    return;
  uint32 isr = *R(VIRTIO_MMIO_INTERRUPT_STATUS);
  *R(VIRTIO_MMIO_INTERRUPT_ACK) = isr;
#else
  (void)virtio_net_pci_isr();
#endif
  if (!net_ready)
    return;
  net_rx_scan();
}

// LoongArch 侧暂时用轮询（中断路由尚未接），由时钟中断调用。
void
virtio_net_poll(void)
{
  if (!net_ready)
    return;
#ifdef ARCH_LOONGARCH
  // 轮询模式下也必须把 ISR 读掉，否则设备会一直拉着中断线
  (void)virtio_net_pci_isr();
#endif
  net_rx_scan();
}

void
virtio_net_init(void)
{
  uint32 status = 0;
  uint64 features;
  uint16 qmax;
  int i;

#ifdef ARCH_LOONGARCH
  if (virtio_net_pci_init() < 0) {
    printf("net: no virtio-net-pci\n");
    return;
  }
#else
  for(int slot = 0; slot < 8; slot++){
    uint64 base = VIRTIO0 + (uint64)slot * 0x1000;
    volatile uint32 *regs = (volatile uint32 *)base;
    if(regs[VIRTIO_MMIO_MAGIC_VALUE / 4] != 0x74726976)
      continue;
    uint32 ver = regs[VIRTIO_MMIO_VERSION / 4];
    if(ver != 1 && ver != 2)
      continue;
    if(regs[VIRTIO_MMIO_DEVICE_ID / 4] != 1)
      continue;
    if(regs[VIRTIO_MMIO_VENDOR_ID / 4] != 0x554d4551)
      continue;
    net_base = base;
    net_version = ver;
    break;
  }
  if(net_base == 0){
    printf("net: no virtio-net\n");
    return;
  }
#endif

  initlock(&netlock, "virtio_net");

  vn_set_status(0);
  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  vn_set_status(status);
  status |= VIRTIO_CONFIG_S_DRIVER;
  vn_set_status(status);

  features = vn_features();
  features &= ~(1ULL << VIRTIO_NET_F_MRG_RXBUF);
  features &= ~(1ULL << VIRTIO_F_ANY_LAYOUT);
  features &= ~(1ULL << VIRTIO_RING_F_EVENT_IDX);
  features &= ~(1ULL << VIRTIO_RING_F_INDIRECT_DESC);
  vn_set_features(features);

  if (net_version == 2) {
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    vn_set_status(status);
    if (!(vn_status() & VIRTIO_CONFIG_S_FEATURES_OK)) {
      printf("net: FEATURES_OK unset\n");
      return;
    }
  }

  qmax = vn_queue_max();
  if (qmax == 0)
    qmax = NUM;
  if (qmax > NUM)
    qmax = NUM;

  txbuf = txbuffer;
#ifndef ARCH_LOONGARCH
  if(net_version == 1){
    memset(netqmem, 0, sizeof(netqmem));
    rxq.desc = (struct virtq_desc *)netqmem[0];
    rxq.avail = (struct virtq_avail *)(netqmem[0] + 128);
    rxq.used = (struct virtq_used *)(netqmem[0] + PGSIZE);
    txq.desc = (struct virtq_desc *)netqmem[1];
    txq.avail = (struct virtq_avail *)(netqmem[1] + 128);
    txq.used = (struct virtq_used *)(netqmem[1] + PGSIZE);
  } else
#endif
  {
    rxq.desc = rxdesc;
    rxq.avail = &rxavail;
    rxq.used = &rxused;
    txq.desc = txdesc;
    txq.avail = &txavail;
    txq.used = &txused;
    memset(rxdesc, 0, sizeof(rxdesc));
    memset(txdesc, 0, sizeof(txdesc));
    memset(&rxavail, 0, sizeof(rxavail));
    memset(&rxused, 0, sizeof(rxused));
    memset(&txavail, 0, sizeof(txavail));
    memset(&txused, 0, sizeof(txused));
  }

  vn_setup_queue(0, &rxq, qmax);
  vn_setup_queue(1, &txq, qmax);
#ifdef ARCH_LOONGARCH
#endif

#ifdef ARCH_LOONGARCH
  // virtio-net-pci 的 MAC 在设备配置空间；这里用固定值，QEMU 会按 NIC 设置。
  netdev.mac[0] = 0x52;
  netdev.mac[1] = 0x54;
  netdev.mac[2] = 0x00;
  netdev.mac[3] = 0x12;
  netdev.mac[4] = 0x34;
  netdev.mac[5] = 0x57;
#else
  for (i = 0; i < ETH_ALEN; i++)
    netdev.mac[i] = *(volatile uint8 *)(net_base + 0x100 + i);
#endif
  netdev.name[0] = 'v';
  netdev.name[1] = 'i';
  netdev.name[2] = 'r';
  netdev.name[3] = 't';
  netdev.name[4] = '0';
  netdev.name[5] = 0;
  netdev.transmit = net_transmit;

  for (i = 0; i < qmax; i++) {
    rxbuf[i] = rxbuffers[i];
    if (rxbuf[i] == 0)
      return;
    rx_post(i);
  }

  net_ready = 1;

  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  vn_set_status(status);
  vn_notify(0);


  if (netdev_register(&netdev) != 0) {
    printf("net: register failed\n");
    net_ready = 0;
  }
}
