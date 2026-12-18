// SPDX-License-Identifier: BSD-2-Clause
// LoongArch virtio block devices over PCI.  Up to two block devices are
// supported so the official test disk and the project system disk can both
// be present.
#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "loongarch.h"
#include "defs.h"
#include "virtio.h"

#define PCI_VENDOR_ID          0x00
#define PCI_DEVICE_ID          0x02
#define PCI_COMMAND            0x04
#define PCI_CAPABILITY_LIST    0x34
#define PCI_BAR0               0x10

#define PCI_COMMAND_IO         0x1
#define PCI_COMMAND_MEMORY     0x2
#define PCI_COMMAND_MASTER     0x4

#define PCI_VENDOR_VIRTIO      0x1af4
#define PCI_DEVICE_VIRTIO_BLK  0x1042

#define PCI_CAP_ID_VNDR        0x09
#define VIRTIO_PCI_CAP_COMMON_CFG 1
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2
#define VIRTIO_PCI_CAP_ISR_CFG    3

#define NVP 2

struct virtio_pci_common_cfg {
  uint32 device_feature_select;
  uint32 device_feature;
  uint32 driver_feature_select;
  uint32 driver_feature;
  uint16 msix_config;
  uint16 num_queues;
  uint8 device_status;
  uint8 config_generation;
  uint16 queue_select;
  uint16 queue_size;
  uint16 queue_msix_vector;
  uint16 queue_enable;
  uint16 queue_notify_off;
  uint64 queue_desc;
  uint64 queue_driver;
  uint64 queue_device;
};

struct vpci_state {
  uint busno, devno, funcno;
  uint64 bar_addr[6];
  volatile struct virtio_pci_common_cfg *common_cfg;
  volatile uint8 *isr_cfg;
  volatile uint16 *notify_cfg;
  uint32 notify_off_multiplier;
};

static struct vpci_state vpci[NVP];
static int vpci_count;
static uint64 next_mmio = PCI_MMIO_BASE & ~DMWIN_MASK;

static uint64
pci_conf_addr(uint bus, uint dev, uint func, uint off)
{
  return PCI_ECAM + (bus << 20) + (dev << 15) + (func << 12) + off;
}

static uint8
pci_read8(uint bus, uint dev, uint func, uint off)
{
  return *(volatile uint8 *)pci_conf_addr(bus, dev, func, off);
}

static uint16
pci_read16(uint bus, uint dev, uint func, uint off)
{
  return *(volatile uint16 *)pci_conf_addr(bus, dev, func, off);
}

static uint32
pci_read32(uint bus, uint dev, uint func, uint off)
{
  return *(volatile uint32 *)pci_conf_addr(bus, dev, func, off);
}

static void
pci_write16(uint bus, uint dev, uint func, uint off, uint16 val)
{
  *(volatile uint16 *)pci_conf_addr(bus, dev, func, off) = val;
}

static void
pci_write32(uint bus, uint dev, uint func, uint off, uint32 val)
{
  *(volatile uint32 *)pci_conf_addr(bus, dev, func, off) = val;
}

static uint64
align_up(uint64 value, uint64 align)
{
  return (value + align - 1) & ~(align - 1);
}

static uint64
alloc_mmio(uint64 size)
{
  uint64 addr;

  size = align_up(size, PGSIZE);
  addr = align_up(next_mmio, size);
  if(addr + size > (PCI_MMIO_BASE & ~DMWIN_MASK) + PCI_MMIO_SIZE)
    panic("virtio pci mmio");
  next_mmio = addr + size;
  return addr;
}

static void
alloc_bars(struct vpci_state *s)
{
  for(int i = 0; i < 6; i++){
    uint off = PCI_BAR0 + i * 4;
    uint32 old = pci_read32(s->busno, s->devno, s->funcno, off);

    pci_write32(s->busno, s->devno, s->funcno, off, 0xffffffff);
    uint32 low = pci_read32(s->busno, s->devno, s->funcno, off);
    pci_write32(s->busno, s->devno, s->funcno, off, old);

    if(low == 0 || low == 0xffffffff)
      continue;
    if(low & 0x1)
      continue;

    uint64 mask;
    uint64 size;
    uint64 addr;
    int type = (low >> 1) & 0x3;

    if(type == 0x2 && i + 1 < 6){
      uint32 oldhi = pci_read32(s->busno, s->devno, s->funcno, off + 4);
      pci_write32(s->busno, s->devno, s->funcno, off + 4, 0xffffffff);
      uint32 high = pci_read32(s->busno, s->devno, s->funcno, off + 4);
      pci_write32(s->busno, s->devno, s->funcno, off + 4, oldhi);
      mask = ((uint64)high << 32) | (low & ~0xf);
      size = -mask;
      addr = alloc_mmio(size);
      pci_write32(s->busno, s->devno, s->funcno, off, (uint32)addr);
      pci_write32(s->busno, s->devno, s->funcno, off + 4,
                  (uint32)(addr >> 32));
      s->bar_addr[i] = addr | DMWIN_MASK;
      i++;
    } else {
      mask = low & ~0xf;
      size = (uint32)(-mask);
      addr = alloc_mmio(size);
      pci_write32(s->busno, s->devno, s->funcno, off, (uint32)addr);
      s->bar_addr[i] = addr | DMWIN_MASK;
    }
  }
}

// Find the idx-th virtio-blk PCI function.
static int
find_device(int idx, struct vpci_state *s)
{
  int seen = 0;

  for(uint dev = 0; dev < 32; dev++){
    for(uint func = 0; func < 8; func++){
      uint16 vendor = pci_read16(0, dev, func, PCI_VENDOR_ID);
      if(vendor != PCI_VENDOR_VIRTIO)
        continue;
      uint16 device = pci_read16(0, dev, func, PCI_DEVICE_ID);
      if(device != PCI_DEVICE_VIRTIO_BLK)
        continue;
      if(seen++ != idx)
        continue;
      s->busno = 0;
      s->devno = dev;
      s->funcno = func;
      return 0;
    }
  }
  return -1;
}

static uint64
cap_addr(struct vpci_state *s, uint8 bar, uint32 off)
{
  if(bar >= 6 || s->bar_addr[bar] == 0)
    panic("virtio pci cap bar");
  return s->bar_addr[bar] + off;
}

static void
parse_caps(struct vpci_state *s)
{
  uint8 cap = pci_read8(s->busno, s->devno, s->funcno, PCI_CAPABILITY_LIST);

  while(cap){
    uint8 id = pci_read8(s->busno, s->devno, s->funcno, cap);
    uint8 next = pci_read8(s->busno, s->devno, s->funcno, cap + 1);

    if(id == PCI_CAP_ID_VNDR){
      uint8 cfg_type = pci_read8(s->busno, s->devno, s->funcno, cap + 3);
      uint8 bar = pci_read8(s->busno, s->devno, s->funcno, cap + 4);
      uint32 offset = pci_read32(s->busno, s->devno, s->funcno, cap + 8);

      if(cfg_type == VIRTIO_PCI_CAP_COMMON_CFG){
        s->common_cfg = (volatile struct virtio_pci_common_cfg *)
                        cap_addr(s, bar, offset);
      } else if(cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG){
        s->notify_cfg = (volatile uint16 *)cap_addr(s, bar, offset);
        s->notify_off_multiplier =
            pci_read32(s->busno, s->devno, s->funcno, cap + 16);
      } else if(cfg_type == VIRTIO_PCI_CAP_ISR_CFG){
        s->isr_cfg = (volatile uint8 *)cap_addr(s, bar, offset);
      }
    }
    cap = next;
  }

  if(s->common_cfg == 0 || s->notify_cfg == 0 || s->isr_cfg == 0)
    panic("virtio pci caps");
}

int
virtio_pci_init(int idx)
{
  struct vpci_state *s;

  if(idx < 0 || idx >= NVP)
    return -1;
  s = &vpci[idx];
  if(find_device(idx, s) < 0)
    return -1;
  alloc_bars(s);
  parse_caps(s);

  pci_write16(s->busno, s->devno, s->funcno, PCI_COMMAND,
              PCI_COMMAND_IO | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
  vpci_count = idx + 1;
  return 0;
}

uint8
virtio_pci_get_status(int idx)
{
  return vpci[idx].common_cfg->device_status;
}

void
virtio_pci_set_status(int idx, uint8 status)
{
  vpci[idx].common_cfg->device_status = status;
}

uint64
virtio_pci_get_features(int idx)
{
  uint64 features;

  vpci[idx].common_cfg->device_feature_select = 0;
  features = vpci[idx].common_cfg->device_feature;
  vpci[idx].common_cfg->device_feature_select = 1;
  features |= ((uint64)vpci[idx].common_cfg->device_feature) << 32;
  return features;
}

void
virtio_pci_set_features(int idx, uint64 features)
{
  vpci[idx].common_cfg->driver_feature_select = 0;
  vpci[idx].common_cfg->driver_feature = features;
  vpci[idx].common_cfg->driver_feature_select = 1;
  vpci[idx].common_cfg->driver_feature = features >> 32;
}

void
virtio_pci_select_queue(int idx, uint16 queue)
{
  vpci[idx].common_cfg->queue_select = queue;
}

uint16
virtio_pci_queue_max(int idx)
{
  return vpci[idx].common_cfg->queue_size;
}

uint16
virtio_pci_queue_ready(int idx)
{
  return vpci[idx].common_cfg->queue_enable;
}

void
virtio_pci_set_queue_num(int idx, uint16 num)
{
  vpci[idx].common_cfg->queue_size = num;
}

void
virtio_pci_set_queue_desc(int idx, uint64 addr)
{
  vpci[idx].common_cfg->queue_desc = addr;
}

void
virtio_pci_set_queue_avail(int idx, uint64 addr)
{
  vpci[idx].common_cfg->queue_driver = addr;
}

void
virtio_pci_set_queue_used(int idx, uint64 addr)
{
  vpci[idx].common_cfg->queue_device = addr;
}

void
virtio_pci_set_queue_ready(int idx, uint16 ready)
{
  vpci[idx].common_cfg->queue_msix_vector = 0xffff;
  vpci[idx].common_cfg->queue_enable = ready;
}

void
virtio_pci_notify(int idx, uint16 queue)
{
  uint16 off;

  vpci[idx].common_cfg->queue_select = queue;
  off = vpci[idx].common_cfg->queue_notify_off;
  *(volatile uint16 *)((uint64)vpci[idx].notify_cfg +
                       off * vpci[idx].notify_off_multiplier) = queue;
}

void
virtio_pci_intr_ack(int idx)
{
  (void)*vpci[idx].isr_cfg;
}
