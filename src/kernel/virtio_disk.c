// SPDX-License-Identifier: BSD-2-Clause
//
// Driver for up to two QEMU virtio block devices.
// RISC-V uses virtio-mmio (modern and legacy); LoongArch uses virtio-pci.
//
#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "proc.h"
#include "virtio.h"

#ifdef ARCH_LOONGARCH
int virtio_pci_init(int);
uint8 virtio_pci_get_status(int);
void virtio_pci_set_status(int, uint8);
uint64 virtio_pci_get_features(int);
void virtio_pci_set_features(int, uint64);
void virtio_pci_select_queue(int, uint16);
uint16 virtio_pci_queue_max(int);
uint16 virtio_pci_queue_ready(int);
void virtio_pci_set_queue_num(int, uint16);
void virtio_pci_set_queue_desc(int, uint64);
void virtio_pci_set_queue_avail(int, uint64);
void virtio_pci_set_queue_used(int, uint64);
void virtio_pci_set_queue_ready(int, uint16);
void virtio_pci_notify(int, uint16);
void virtio_pci_intr_ack(int);
#else
#define R(d, r) ((volatile uint32 *)((d)->base + (r)))
#endif

#define NDISK 2

static uint64
virtio_dma_addr(void *addr)
{
#ifdef ARCH_LOONGARCH
  return ((uint64)addr) & ~DMWIN_MASK;
#else
  return (uint64)addr;
#endif
}

struct vdisk {
  uint64 base;
  int slot;
  int irq;
  int idx;
  uint32 version;

  struct virtq_desc *desc;
  struct virtq_avail *avail;
  struct virtq_used *used;

  char free[NUM];
  uint16 used_idx;
  struct {
    struct buf *b;
    char status;
  } info[NUM];
  struct virtio_blk_req ops[NUM];
  struct spinlock vdisk_lock;
};

static struct vdisk vdisks[NDISK];
static int ndisk;
static int root_disk = 0;
static int ext4_disk = 0;

#ifndef ARCH_LOONGARCH
// Legacy virtio-mmio needs one contiguous, page-aligned two-page ring per
// device.  Use the same layout for modern devices so both paths share code.
static char vdisk_qmem[NDISK][2 * PGSIZE] __attribute__((aligned(PGSIZE)));
#endif

static uint8
vd_get_status(struct vdisk *d)
{
#ifdef ARCH_LOONGARCH
  return virtio_pci_get_status(d->idx);
#else
  return *R(d, VIRTIO_MMIO_STATUS);
#endif
}

static void
vd_set_status(struct vdisk *d, uint8 status)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_set_status(d->idx, status);
#else
  *R(d, VIRTIO_MMIO_STATUS) = status;
#endif
}

static uint64
vd_get_features(struct vdisk *d)
{
#ifdef ARCH_LOONGARCH
  return virtio_pci_get_features(d->idx);
#else
  return *R(d, VIRTIO_MMIO_DEVICE_FEATURES);
#endif
}

static void
vd_set_features(struct vdisk *d, uint64 features)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_set_features(d->idx, features);
#else
  *R(d, VIRTIO_MMIO_DRIVER_FEATURES) = (uint32)features;
#endif
}

static void
vd_select_queue(struct vdisk *d, uint16 queue)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_select_queue(d->idx, queue);
#else
  *R(d, VIRTIO_MMIO_QUEUE_SEL) = queue;
#endif
}

static uint16
vd_queue_max(struct vdisk *d)
{
#ifdef ARCH_LOONGARCH
  return virtio_pci_queue_max(d->idx);
#else
  return *R(d, VIRTIO_MMIO_QUEUE_NUM_MAX);
#endif
}

static uint16
vd_queue_ready(struct vdisk *d)
{
#ifdef ARCH_LOONGARCH
  return virtio_pci_queue_ready(d->idx);
#else
  return *R(d, VIRTIO_MMIO_QUEUE_READY);
#endif
}

static void
vd_setup_queue(struct vdisk *d, uint16 queue, uint16 num, void *desc,
               void *avail, void *used)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_select_queue(d->idx, queue);
  virtio_pci_set_queue_num(d->idx, num);
  virtio_pci_set_queue_desc(d->idx, virtio_dma_addr(desc));
  virtio_pci_set_queue_avail(d->idx, virtio_dma_addr(avail));
  virtio_pci_set_queue_used(d->idx, virtio_dma_addr(used));
#else
  *R(d, VIRTIO_MMIO_QUEUE_NUM) = num;
  *R(d, VIRTIO_MMIO_QUEUE_DESC_LOW) = virtio_dma_addr(desc);
  *R(d, VIRTIO_MMIO_QUEUE_DESC_HIGH) = virtio_dma_addr(desc) >> 32;
  *R(d, VIRTIO_MMIO_DRIVER_DESC_LOW) = virtio_dma_addr(avail);
  *R(d, VIRTIO_MMIO_DRIVER_DESC_HIGH) = virtio_dma_addr(avail) >> 32;
  *R(d, VIRTIO_MMIO_DEVICE_DESC_LOW) = virtio_dma_addr(used);
  *R(d, VIRTIO_MMIO_DEVICE_DESC_HIGH) = virtio_dma_addr(used) >> 32;
#endif
}

static void
vd_set_queue_ready(struct vdisk *d, uint16 ready)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_set_queue_ready(d->idx, ready);
#else
  *R(d, VIRTIO_MMIO_QUEUE_READY) = ready;
#endif
}

static void
vd_notify(struct vdisk *d, uint16 queue)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_notify(d->idx, queue);
#else
  (void)queue;
  *R(d, VIRTIO_MMIO_QUEUE_NOTIFY) = 0;
#endif
}

static void
vd_intr_ack(struct vdisk *d)
{
#ifdef ARCH_LOONGARCH
  virtio_pci_intr_ack(d->idx);
#else
  *R(d, VIRTIO_MMIO_INTERRUPT_ACK) =
      *R(d, VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;
#endif
}

static void
vdisk_init_one(struct vdisk *d)
{
  uint32 status = 0;

  initlock(&d->vdisk_lock, "virtio_disk");
  vd_set_status(d, status);
#ifdef ARCH_LOONGARCH
  while(vd_get_status(d) != 0)
    ;
#endif

  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  vd_set_status(d, status);
  status |= VIRTIO_CONFIG_S_DRIVER;
  vd_set_status(d, status);

  uint64 features = vd_get_features(d);
  features &= ~(1ULL << VIRTIO_BLK_F_RO);
  features &= ~(1ULL << VIRTIO_BLK_F_SCSI);
  features &= ~(1ULL << VIRTIO_BLK_F_CONFIG_WCE);
  features &= ~(1ULL << VIRTIO_BLK_F_MQ);
  features &= ~(1ULL << VIRTIO_F_ANY_LAYOUT);
  features &= ~(1ULL << VIRTIO_RING_F_EVENT_IDX);
  features &= ~(1ULL << VIRTIO_RING_F_INDIRECT_DESC);
#ifdef ARCH_LOONGARCH
  features &= (1ULL << VIRTIO_F_VERSION_1);
#endif
  vd_set_features(d, features);

  // Legacy devices do not support FEATURES_OK.
  if(d->version == 2){
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    vd_set_status(d, status);
    status = vd_get_status(d);
    if(!(status & VIRTIO_CONFIG_S_FEATURES_OK))
      panic("virtio disk FEATURES_OK unset");
  }

  vd_select_queue(d, 0);
  if(d->version == 2 && vd_queue_ready(d)){
#ifdef ARCH_LOONGARCH
    vd_set_queue_ready(d, 0);
#else
    panic("virtio disk should not be ready");
#endif
  }

  uint32 max = vd_queue_max(d);
  if(max == 0)
    panic("virtio disk has no queue 0");
  if(max < NUM)
    panic("virtio disk max queue too short");

#ifdef ARCH_LOONGARCH
  d->desc = kalloc();
  d->avail = kalloc();
  d->used = kalloc();
  if(!d->desc || !d->avail || !d->used)
    panic("virtio disk kalloc");
  memset(d->desc, 0, PGSIZE);
  memset(d->avail, 0, PGSIZE);
  memset(d->used, 0, PGSIZE);
#else
  char *qmem = vdisk_qmem[d->idx];
  memset(qmem, 0, 2 * PGSIZE);
  d->desc = (struct virtq_desc *)qmem;
  d->avail = (struct virtq_avail *)(qmem + 128);
  d->used = (struct virtq_used *)(qmem + PGSIZE);
  if(d->version == 1){
    *R(d, VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;
    *R(d, VIRTIO_MMIO_QUEUE_ALIGN) = PGSIZE;
    *R(d, VIRTIO_MMIO_QUEUE_NUM) = NUM;
    *R(d, VIRTIO_MMIO_QUEUE_PFN) = (uint64)qmem >> 12;
  }
#endif

  if(d->version == 2){
    vd_setup_queue(d, 0, NUM, d->desc, d->avail, d->used);
    vd_set_queue_ready(d, 1);
  }

  for(int i = 0; i < NUM; i++)
    d->free[i] = 1;

  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  vd_set_status(d, status);
}

static int
vdisk_pending_one(struct vdisk *d)
{
  __sync_synchronize();
  return d->used_idx != *(volatile uint16 *)&d->used->idx;
}

// Blocking, interrupt-disabled read used only to identify disks at boot.
static int
vdisk_probe_read(struct vdisk *d, uint64 blockno, uchar *dst)
{
  struct virtio_blk_req *req = &d->ops[0];
  int spin;

  push_off();
  req->type = VIRTIO_BLK_T_IN;
  req->reserved = 0;
  req->sector = blockno * (BSIZE / 512);

  d->desc[0].addr = virtio_dma_addr(req);
  d->desc[0].len = sizeof(struct virtio_blk_req);
  d->desc[0].flags = VRING_DESC_F_NEXT;
  d->desc[0].next = 1;
  d->desc[1].addr = virtio_dma_addr(dst);
  d->desc[1].len = BSIZE;
  d->desc[1].flags = VRING_DESC_F_WRITE | VRING_DESC_F_NEXT;
  d->desc[1].next = 2;
  d->desc[2].addr = virtio_dma_addr(&d->info[0].status);
  d->desc[2].len = 1;
  d->desc[2].flags = VRING_DESC_F_WRITE;
  d->desc[2].next = 0;
  d->info[0].status = 0xff;

  d->avail->ring[d->avail->idx % NUM] = 0;
  __sync_synchronize();
  d->avail->idx += 1;
  __sync_synchronize();
  vd_notify(d, 0);

  for(spin = 0; spin < 100000000; spin++){
    if(vdisk_pending_one(d))
      break;
    __sync_synchronize();
  }
  if(!vdisk_pending_one(d)){
    pop_off();
    return -1;
  }

  vd_intr_ack(d);
  uint16 id = d->used->ring[d->used_idx % NUM].id;
  uchar st = d->info[0].status;
  d->used_idx += 1;
  for(int i = 0; i < 3; i++){
    d->desc[i].addr = 0;
    d->desc[i].len = 0;
    d->desc[i].flags = 0;
    d->desc[i].next = 0;
  }
  for(int i = 0; i < NUM; i++)
    d->free[i] = 1;
  pop_off();
  return (id == 0 && st == 0) ? 0 : -1;
}

static void
vdisk_probe_roles(void)
{
  uchar *buf = kalloc();
  int xv = -1, ex = -1;

  if(buf == 0)
    panic("virtio disk probe kalloc");
  for(int i = 0; i < ndisk; i++){
    if(vdisk_probe_read(&vdisks[i], 1, buf) < 0)
      continue;
    if(*(uint32 *)buf == FSMAGIC && xv < 0)
      xv = i;
    else if(*(uint16 *)(buf + 56) == 0xEF53 && ex < 0)
      ex = i;
  }
  kfree(buf);

  if(xv < 0)
    xv = 0;
  root_disk = xv;
  if(ndisk > 1){
    if(ex >= 0 && ex != root_disk)
      ext4_disk = ex;
    else
      ext4_disk = (root_disk == 0) ? 1 : 0;
  } else {
    ext4_disk = root_disk;
  }
}

void
virtio_disk_init(void)
{
#ifdef ARCH_LOONGARCH
  for(int i = 0; i < NDISK; i++){
    struct vdisk *d = &vdisks[ndisk];
    d->idx = i;
    d->slot = -1;
    d->irq = 0;
    d->version = 2;
    if(virtio_pci_init(i) < 0)
      break;
    vdisk_init_one(d);
    ndisk++;
  }
  if(ndisk == 0)
    panic("virtio pci disk");
#else
  for(int slot = 0; slot < 8 && ndisk < NDISK; slot++){
    volatile uint32 *regs =
        (volatile uint32 *)(VIRTIO0 + (uint64)slot * 0x1000);
    if(regs[VIRTIO_MMIO_MAGIC_VALUE / 4] != 0x74726976)
      continue;
    uint32 version = regs[VIRTIO_MMIO_VERSION / 4];
    if(version != 1 && version != 2)
      continue;
    if(regs[VIRTIO_MMIO_DEVICE_ID / 4] != 2)
      continue;
    if(regs[VIRTIO_MMIO_VENDOR_ID / 4] != 0x554d4551)
      continue;
    struct vdisk *d = &vdisks[ndisk];
    d->base = VIRTIO0 + (uint64)slot * 0x1000;
    d->slot = slot;
    d->irq = slot + 1;
    d->idx = ndisk;
    d->version = version;
    vdisk_init_one(d);
    ndisk++;
  }
  if(ndisk == 0)
    panic("could not find virtio disk");
#endif
  vdisk_probe_roles();
}

static int
alloc_desc(struct vdisk *d)
{
  for(int i = 0; i < NUM; i++){
    if(d->free[i]){
      d->free[i] = 0;
      return i;
    }
  }
  return -1;
}

static void
free_desc(struct vdisk *d, int i)
{
  if(i >= NUM)
    panic("free_desc 1");
  if(d->free[i])
    panic("free_desc 2");
  d->desc[i].addr = 0;
  d->desc[i].len = 0;
  d->desc[i].flags = 0;
  d->desc[i].next = 0;
  d->free[i] = 1;
  wakeup(&d->free[0]);
}

static void
free_chain(struct vdisk *d, int i)
{
  while(1){
    int flag = d->desc[i].flags;
    int nxt = d->desc[i].next;
    free_desc(d, i);
    if(flag & VRING_DESC_F_NEXT)
      i = nxt;
    else
      break;
  }
}

static int
alloc3_desc(struct vdisk *d, int *idx)
{
  for(int i = 0; i < 3; i++){
    idx[i] = alloc_desc(d);
    if(idx[i] < 0){
      for(int j = 0; j < i; j++)
        free_desc(d, idx[j]);
      return -1;
    }
  }
  return 0;
}

void
virtio_disk_rw(struct buf *b, int write)
{
  uint64 blockno = b->blockno;
  struct vdisk *d;

  if(b->dev == EXT4DEV){
    d = &vdisks[ext4_disk];
  } else {
    if(b->dev == EXT2DEV)
      blockno += FSSIZE;
    else if(b->dev == FAT32DEV)
      blockno += FAT32START;
    d = &vdisks[root_disk];
  }

  uint64 sector = blockno * (BSIZE / 512);

  acquire(&d->vdisk_lock);

  int idx[3];
  while(1){
    if(alloc3_desc(d, idx) == 0)
      break;
    sleep(&d->free[0], &d->vdisk_lock);
  }

  struct virtio_blk_req *buf0 = &d->ops[idx[0]];
  if(write)
    buf0->type = VIRTIO_BLK_T_OUT;
  else
    buf0->type = VIRTIO_BLK_T_IN;
  buf0->reserved = 0;
  buf0->sector = sector;

  d->desc[idx[0]].addr = virtio_dma_addr(buf0);
  d->desc[idx[0]].len = sizeof(struct virtio_blk_req);
  d->desc[idx[0]].flags = VRING_DESC_F_NEXT;
  d->desc[idx[0]].next = idx[1];

  d->desc[idx[1]].addr = virtio_dma_addr(b->data);
  d->desc[idx[1]].len = BSIZE;
  if(write)
    d->desc[idx[1]].flags = 0;
  else
    d->desc[idx[1]].flags = VRING_DESC_F_WRITE;
  d->desc[idx[1]].flags |= VRING_DESC_F_NEXT;
  d->desc[idx[1]].next = idx[2];

  d->info[idx[0]].status = 0xff;
  d->desc[idx[2]].addr = virtio_dma_addr(&d->info[idx[0]].status);
  d->desc[idx[2]].len = 1;
  d->desc[idx[2]].flags = VRING_DESC_F_WRITE;
  d->desc[idx[2]].next = 0;

  b->disk = 1;
  d->info[idx[0]].b = b;

  d->avail->ring[d->avail->idx % NUM] = idx[0];
  __sync_synchronize();
  d->avail->idx += 1;
  __sync_synchronize();

  vd_notify(d, 0);

#ifdef ARCH_LOONGARCH
  for(int spin = 0; spin < 1000000; spin++){
    if(*(volatile uint16 *)&d->used->idx != d->used_idx)
      break;
  }
  if(*(volatile uint16 *)&d->used->idx != d->used_idx){
    release(&d->vdisk_lock);
    virtio_disk_intr();
    acquire(&d->vdisk_lock);
  }
#endif

  while(b->disk == 1)
    sleep(b, &d->vdisk_lock);

  d->info[idx[0]].b = 0;
  free_chain(d, idx[0]);

  release(&d->vdisk_lock);
}

static void
vdisk_intr_one(struct vdisk *d)
{
  acquire(&d->vdisk_lock);

  vd_intr_ack(d);
  __sync_synchronize();

  while(d->used_idx != *(volatile uint16 *)&d->used->idx){
    __sync_synchronize();
    int id = d->used->ring[d->used_idx % NUM].id;
    if(d->info[id].status != 0)
      panic("virtio_disk_intr status");
    struct buf *b = d->info[id].b;
    b->disk = 0;
    wakeup(b);
    d->used_idx += 1;
  }

  release(&d->vdisk_lock);
}

void
virtio_disk_intr(void)
{
  for(int i = 0; i < ndisk; i++)
    vdisk_intr_one(&vdisks[i]);
}

int
virtio_disk_pending(void)
{
  for(int i = 0; i < ndisk; i++)
    if(vdisk_pending_one(&vdisks[i]))
      return 1;
  return 0;
}

void
virtio_disk_watchdog(void)
{
  for(int i = 0; i < ndisk; i++){
    struct vdisk *d = &vdisks[i];
    if(d->vdisk_lock.locked)
      continue;
    if(vdisk_pending_one(d))
      vdisk_intr_one(d);
  }
}
