// SPDX-License-Identifier: BSD-2-Clause
//
// Minimal EXT4 backend for the official test disk.
// Supports 4 KiB blocks, group descriptors with 64-bit fields, extent trees
// for the files on the official image, and direct/indirect mapping for files
// and directories created by this kernel.  Directory entries are presented in
// the xv6 struct dirent format; names longer than DIRSIZ are matched by their
// DIRSIZ prefix, like ext2.
//
#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "proc.h"
#include "file.h"
#include "vfs.h"

#define EXT4_SUPER_OFFSET 1024
#define EXT4_SUPER_MAGIC  0xEF53
#define EXT4_ROOT_INO     2
#define EXT4_N_BLOCKS     15
#define EXT4_NAME_MAX     255

#define EXT4_S_IFMT       0xF000
#define EXT4_S_IFREG      0x8000
#define EXT4_S_IFDIR      0x4000

#define EXT4_EXTENTS_FL   0x80000
#define EXT4_EXT_MAGIC    0xF30A
#define EXT4_FT_REG_FILE  1
#define EXT4_FT_DIR       2
#define EXT4_FEATURE_INCOMPAT_64BIT 0x80
#define EXT4_FEATURE_INCOMPAT_EXTENTS 0x40

struct ext4_fs {
  int used;
  uint dev;
  uint block_size;
  uint inode_size;
  uint desc_size;
  uint blocks_per_group;
  uint inodes_per_group;
  uint first_data_block;
  uint blocks_count;
  uint inodes_count;
  uint feature_incompat;
  uint groups;
  uint alloc_block_group, alloc_block_bit;
  uint alloc_inode_group, alloc_inode_bit;
};

static struct ext4_fs ext4fs;
static struct inode_ops ext4_inode_ops;
static struct fs_ops ext4_fs_ops;

// Directory entry reads are sequential in practice (ls/getdents).  Without
// a cursor every dirent read rescans the whole directory, which makes a
// recursive find over the official image quadratic.  The cache stores only a
// (block, offset, consumed-entry-count) hint keyed by inode.
#define E4_DCACHE_SLOTS 32
struct e4_dcache {
  uint dev, inum, size, boff, pos, seen, gen;
  int valid;
};
static struct e4_dcache e4_dcache[E4_DCACHE_SLOTS];
static struct spinlock e4_dcache_lock;
static uint e4_dircache_gen = 1;
static int e4_dircache_ready;

// Name lookup cache.  A lookup by name otherwise rescans every directory
// block, which turns recursive walks (find/du) into O(N^2) disk reads.
#define E4_LCACHE_SLOTS 64
#define E4_LBLOCK_ENTS 192
#define E4_LCACHE_MAX 50000
struct e4_lentry {
  uint ino;
  uchar nl;
  char name[DIRSIZ + 1];
};
struct e4_lblock {
  struct e4_lblock *next;
  uint n;
  struct e4_lentry ent[E4_LBLOCK_ENTS];
};
struct e4_lcache {
  uint dev, inum, size, gen;
  struct e4_lblock *blocks;
  uint count;
  int valid;
};
static struct e4_lcache e4_lcache[E4_LCACHE_SLOTS];

static void
e4_dircache_init(void)
{
  if(!e4_dircache_ready){
    initlock(&e4_dcache_lock, "e4dcache");
    e4_dircache_ready = 1;
  }
}

static void
e4_dircache_changed(void)
{
  if(!e4_dircache_ready)
    return;
  acquire(&e4_dcache_lock);
  e4_dircache_gen++;
  release(&e4_dcache_lock);
}

static int
e4_dircache_lookup(struct inode *ip, uint want, uint *boff, uint *pos,
                   uint *seen)
{
  int i, found = 0;

  if(!e4_dircache_ready)
    return 0;
  acquire(&e4_dcache_lock);
  for(i = 0; i < E4_DCACHE_SLOTS; i++){
    struct e4_dcache *d = &e4_dcache[i];

    if(d->valid && d->dev == ip->dev && d->inum == ip->inum &&
       d->gen == e4_dircache_gen && d->size == ip->size &&
       want >= d->seen){
      *boff = d->boff;
      *pos = d->pos;
      *seen = d->seen;
      found = 1;
      break;
    }
  }
  release(&e4_dcache_lock);
  return found;
}

static void
e4_dircache_store(struct inode *ip, uint boff, uint pos, uint seen)
{
  int i, slot = -1, empty = -1;
  struct e4_dcache *d;

  if(!e4_dircache_ready)
    return;
  acquire(&e4_dcache_lock);
  for(i = 0; i < E4_DCACHE_SLOTS; i++){
    struct e4_dcache *cur = &e4_dcache[i];

    if(cur->valid && cur->dev == ip->dev && cur->inum == ip->inum){
      slot = i;
      break;
    }
    if(!cur->valid && empty < 0)
      empty = i;
  }
  if(slot < 0)
    slot = empty >= 0 ? empty : (int)(ip->inum % E4_DCACHE_SLOTS);
  d = &e4_dcache[slot];
  d->dev = ip->dev;
  d->inum = ip->inum;
  d->size = ip->size;
  d->boff = boff;
  d->pos = pos;
  d->seen = seen;
  d->gen = e4_dircache_gen;
  d->valid = 1;
  release(&e4_dcache_lock);
}

static uint
e4_min(uint a, uint b)
{
  return a < b ? a : b;
}

static uint
e4_rd16(uchar *p, uint off)
{
  return p[off] | ((uint)p[off + 1] << 8);
}

static uint
e4_rd32(uchar *p, uint off)
{
  return (uint)p[off] | ((uint)p[off + 1] << 8) |
         ((uint)p[off + 2] << 16) | ((uint)p[off + 3] << 24);
}

static void
e4_wr16(uchar *p, uint off, uint v)
{
  p[off] = v;
  p[off + 1] = v >> 8;
}

static void
e4_wr32(uchar *p, uint off, uint v)
{
  p[off] = v;
  p[off + 1] = v >> 8;
  p[off + 2] = v >> 16;
  p[off + 3] = v >> 24;
}

static uint
e4_align4(uint x)
{
  return (x + 3) & ~3U;
}

static int
e4_namelen(char *name)
{
  int len;

  for(len = 0; len < DIRSIZ && name[len]; len++)
    ;
  return len;
}

static int
e4_nameeq(char *a, char *b, int blen)
{
  int alen = e4_namelen(a);

  if(alen != blen)
    return 0;
  return memcmp(a, b, alen) == 0;
}

static short
e4_mode_to_type(ushort mode)
{
  if((mode & EXT4_S_IFMT) == EXT4_S_IFDIR)
    return T_DIR;
  return T_FILE;
}

static int
e4_supported_mode(ushort mode)
{
  mode &= EXT4_S_IFMT;
  return mode == EXT4_S_IFDIR || mode == EXT4_S_IFREG;
}

static int
e4_read_gd(struct ext4_fs *fs, uint group, uchar *gd)
{
  uint64 off;

  if(group >= fs->groups)
    return -1;
  off = ((uint64)fs->first_data_block + 1) * fs->block_size +
        (uint64)group * fs->desc_size;
  if(off + 64 > 0x100000000ULL)
    return -1;
  return block_read_bytes(fs->dev, (uint)off, gd, 64) == 64 ? 0 : -1;
}

static int
e4_inode_offset(struct ext4_fs *fs, uint inum, uint64 *off)
{
  uint group, index;
  uchar gd[64];
  uint64 inode_table;

  if(inum == 0 || inum > fs->inodes_count)
    return -1;
  group = (inum - 1) / fs->inodes_per_group;
  index = (inum - 1) % fs->inodes_per_group;
  if(e4_read_gd(fs, group, gd) < 0)
    return -1;

  inode_table = e4_rd32(gd, 8);
  if(fs->desc_size > 32 && (fs->feature_incompat & EXT4_FEATURE_INCOMPAT_64BIT))
    inode_table |= (uint64)e4_rd32(gd, 40) << 32;
  *off = inode_table * fs->block_size + (uint64)index * fs->inode_size;
  return *off + 128 <= 0x100000000ULL ? 0 : -1;
}

// inum -> raw on-disk inode bytes (128 bytes is enough for every field we use).
static int
e4_read_dinode(struct ext4_fs *fs, uint inum, uchar *di)
{
  uint64 off;

  if(e4_inode_offset(fs, inum, &off) < 0)
    return -1;
  return block_read_bytes(fs->dev, (uint)off, di, 128) == 128 ? 0 : -1;
}

static int
e4_write_dinode(struct ext4_fs *fs, uint inum, uchar *di)
{
  uint64 off;

  if(e4_inode_offset(fs, inum, &off) < 0)
    return -1;
  return block_write_bytes(fs->dev, (uint)off, di, 128) == 128 ? 0 : -1;
}

static uint64
e4_gd_field(struct ext4_fs *fs, uchar *gd, uint off)
{
  uint64 v = e4_rd32(gd, off);

  if(fs->desc_size > 32 && (fs->feature_incompat & EXT4_FEATURE_INCOMPAT_64BIT))
    v |= (uint64)e4_rd32(gd, off + 32) << 32;
  return v;
}

static uint
e4_alloc_block(struct ext4_fs *fs)
{
  uchar gd[64], *bmp;
  uint g, i, start, bno, n = fs->groups;

  if(n == 0)
    return 0;

  for(uint pass = 0; pass < n; pass++){
    uint64 bitmap;

    g = (fs->alloc_block_group + pass) % n;
    if(e4_read_gd(fs, g, gd) < 0)
      continue;
    bitmap = e4_gd_field(fs, gd, 0);
    if(bitmap == 0 || bitmap >= (uint64)fs->blocks_count)
      continue;
    bmp = kalloc();
    if(bmp == 0)
      return 0;
    if(block_read_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                        fs->block_size) != fs->block_size){
      kfree(bmp);
      continue;
    }

    start = (pass == 0) ? fs->alloc_block_bit : 0;
    if(start >= fs->blocks_per_group)
      start = 0;
    for(i = start; i < fs->blocks_per_group; i++){
      bno = g * fs->blocks_per_group + fs->first_data_block + i;
      if(bno >= fs->blocks_count)
        break;
      if(bmp[i / 8] & (1U << (i % 8)))
        continue;
      bmp[i / 8] |= 1U << (i % 8);
      if(block_write_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                           fs->block_size) != fs->block_size){
        kfree(bmp);
        return 0;
      }
      fs->alloc_block_group = g;
      fs->alloc_block_bit = i + 1;
      if(fs->alloc_block_bit >= fs->blocks_per_group){
        fs->alloc_block_bit = 0;
        fs->alloc_block_group = (g + 1) % n;
      }
      kfree(bmp);
      return bno;
    }
    kfree(bmp);
  }
  if(fs->alloc_block_group != 0 || fs->alloc_block_bit != 0){
    fs->alloc_block_group = 0;
    fs->alloc_block_bit = 0;
    return e4_alloc_block(fs);
  }
  return 0;
}

static void
e4_free_block(struct ext4_fs *fs, uint bno)
{
  uchar gd[64], *bmp;
  uint64 bitmap;
  uint group, index;

  if(bno < fs->first_data_block || bno >= fs->blocks_count)
    return;
  group = (bno - fs->first_data_block) / fs->blocks_per_group;
  index = (bno - fs->first_data_block) % fs->blocks_per_group;
  if(e4_read_gd(fs, group, gd) < 0)
    return;
  bitmap = e4_gd_field(fs, gd, 0);
  if(bitmap == 0)
    return;
  bmp = kalloc();
  if(bmp == 0)
    return;
  if(block_read_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                      fs->block_size) == fs->block_size){
    bmp[index / 8] &= ~(1U << (index % 8));
    block_write_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                      fs->block_size);
  }
  kfree(bmp);
}

static uint
e4_alloc_inode(struct ext4_fs *fs)
{
  uchar gd[64], *bmp;
  uint g, i, start, ino, n = fs->groups;

  if(n == 0)
    return 0;
  for(uint pass = 0; pass < n; pass++){
    uint64 bitmap;

    g = (fs->alloc_inode_group + pass) % n;
    if(e4_read_gd(fs, g, gd) < 0)
      continue;
    bitmap = e4_gd_field(fs, gd, 4);
    if(bitmap == 0)
      continue;
    bmp = kalloc();
    if(bmp == 0)
      return 0;
    if(block_read_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                        fs->block_size) != fs->block_size){
      kfree(bmp);
      continue;
    }
    start = (pass == 0) ? fs->alloc_inode_bit : 0;
    if(start >= fs->inodes_per_group)
      start = 0;
    for(i = start; i < fs->inodes_per_group; i++){
      ino = g * fs->inodes_per_group + i + 1;
      if(ino > fs->inodes_count)
        break;
      if(bmp[i / 8] & (1U << (i % 8)))
        continue;
      bmp[i / 8] |= 1U << (i % 8);
      if(block_write_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                           fs->block_size) != fs->block_size){
        kfree(bmp);
        return 0;
      }
      fs->alloc_inode_group = g;
      fs->alloc_inode_bit = i + 1;
      if(fs->alloc_inode_bit >= fs->inodes_per_group){
        fs->alloc_inode_bit = 0;
        fs->alloc_inode_group = (g + 1) % n;
      }
      kfree(bmp);
      return ino;
    }
    kfree(bmp);
  }
  if(fs->alloc_inode_group != 0 || fs->alloc_inode_bit != 0){
    fs->alloc_inode_group = 0;
    fs->alloc_inode_bit = 0;
    return e4_alloc_inode(fs);
  }
  return 0;
}

static void
e4_free_inode(struct ext4_fs *fs, uint inum)
{
  uchar gd[64], *bmp;
  uint64 bitmap;
  uint group, index;

  if(inum == 0 || inum > fs->inodes_count)
    return;
  group = (inum - 1) / fs->inodes_per_group;
  index = (inum - 1) % fs->inodes_per_group;
  if(e4_read_gd(fs, group, gd) < 0)
    return;
  bitmap = e4_gd_field(fs, gd, 4);
  if(bitmap == 0)
    return;
  bmp = kalloc();
  if(bmp == 0)
    return;
  if(block_read_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                      fs->block_size) == fs->block_size){
    bmp[index / 8] &= ~(1U << (index % 8));
    block_write_bytes(fs->dev, (uint)bitmap * fs->block_size, bmp,
                      fs->block_size);
  }
  kfree(bmp);
}

static int
e4_zero_block(struct ext4_fs *fs, uint bno)
{
  uchar *buf = kalloc();
  int r;

  if(buf == 0)
    return -1;
  memset(buf, 0, fs->block_size);
  r = block_write_bytes(fs->dev, bno * fs->block_size, buf,
                        fs->block_size) == fs->block_size ? 0 : -1;
  kfree(buf);
  return r;
}

static uint
e4_legacy_get(struct inode *ip, uint bn, uchar *meta, int alloc)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  uint bno;

  if(bn < 12){
    bno = ip->ext4_block[bn];
    if(bno == 0 && alloc){
      bno = e4_alloc_block(fs);
      if(bno == 0)
        return 0;
      if(e4_zero_block(fs, bno) < 0)
        return 0;
      ip->ext4_block[bn] = bno;
    }
    return bno;
  }

  bn -= 12;
  if(bn < fs->block_size / 4){
    if(ip->ext4_block[12] == 0){
      if(!alloc)
        return 0;
      bno = e4_alloc_block(fs);
      if(bno == 0)
        return 0;
      if(e4_zero_block(fs, bno) < 0)
        return 0;
      ip->ext4_block[12] = bno;
    }
    if(block_read_bytes(fs->dev, ip->ext4_block[12] * fs->block_size, meta,
                        fs->block_size) != fs->block_size)
      return 0;
    bno = e4_rd32(meta, bn * 4);
    if(bno == 0 && alloc){
      bno = e4_alloc_block(fs);
      if(bno == 0)
        return 0;
      if(e4_zero_block(fs, bno) < 0)
        return 0;
      e4_wr32(meta, bn * 4, bno);
      if(block_write_bytes(fs->dev, ip->ext4_block[12] * fs->block_size, meta,
                           fs->block_size) != fs->block_size)
        return 0;
    }
    return bno;
  }
  return 0;
}

static int
e4_sync_inode(struct inode *ip)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  uchar di[128];
  int i;

  if(e4_read_dinode(fs, ip->inum, di) < 0)
    return -1;
  e4_wr16(di, 26, ip->nlink);
  e4_wr32(di, 4, ip->size);
  e4_wr32(di, 108, 0);
  e4_wr32(di, 32, ip->ext4_flags);
  for(i = 0; i < 15; i++)
    e4_wr32(di, 40 + i * 4, ip->ext4_block[i]);
  return e4_write_dinode(fs, ip->inum, di);
}

static void
e4_free_indirect(struct ext4_fs *fs, uint blk, int level)
{
  uchar *buf;
  uint i;

  if(blk == 0)
    return;
  buf = kalloc();
  if(buf == 0)
    return;
  if(block_read_bytes(fs->dev, blk * fs->block_size, buf,
                      fs->block_size) != fs->block_size){
    kfree(buf);
    return;
  }
  for(i = 0; i < fs->block_size / 4; i++){
    uint child = e4_rd32(buf, i * 4);
    if(child == 0)
      continue;
    if(level == 1)
      e4_free_block(fs, child);
    else
      e4_free_indirect(fs, child, level - 1);
  }
  kfree(buf);
  e4_free_block(fs, blk);
}

static void
e4_free_legacy_map(struct inode *ip)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  int i;

  for(i = 0; i < 12; i++)
    if(ip->ext4_block[i])
      e4_free_block(fs, ip->ext4_block[i]);
  if(ip->ext4_block[12])
    e4_free_indirect(fs, ip->ext4_block[12], 1);
  if(ip->ext4_block[13])
    e4_free_indirect(fs, ip->ext4_block[13], 2);
  if(ip->ext4_block[14])
    e4_free_indirect(fs, ip->ext4_block[14], 3);
}

static void e4_free_extent_node(struct ext4_fs *fs, uint blk, int depth);

static void
e4_free_extent_node(struct ext4_fs *fs, uint blk, int depth)
{
  uchar *buf;
  uint entries, i;

  if(blk == 0)
    return;
  buf = kalloc();
  if(buf == 0)
    return;
  if(block_read_bytes(fs->dev, blk * fs->block_size, buf,
                      fs->block_size) != fs->block_size ||
     e4_rd16(buf, 0) != EXT4_EXT_MAGIC){
    kfree(buf);
    return;
  }
  entries = e4_rd16(buf, 2);
  for(i = 0; i < entries; i++){
    uchar *e = buf + 12 + i * 12;
    if(depth == 0){
      uint len = e4_rd16(e, 4) & 0x7fff;
      uint64 start = e4_rd32(e, 8) | ((uint64)e4_rd16(e, 6) << 32);
      for(uint j = 0; j < len; j++)
        e4_free_block(fs, (uint)(start + j));
    } else {
      uint64 child = e4_rd32(e, 4) | ((uint64)e4_rd16(e, 8) << 32);
      if(child && child < fs->blocks_count)
        e4_free_extent_node(fs, (uint)child, depth - 1);
    }
  }
  kfree(buf);
  e4_free_block(fs, blk);
}

static void
e4_free_extent_root(struct ext4_fs *fs, uchar *root)
{
  uint entries, i, depth;

  if(e4_rd16(root, 0) != EXT4_EXT_MAGIC)
    return;
  depth = e4_rd16(root, 6);
  entries = e4_rd16(root, 2);
  for(i = 0; i < entries; i++){
    uchar *e = root + 12 + i * 12;
    if(depth == 0){
      uint len = e4_rd16(e, 4) & 0x7fff;
      uint64 start = e4_rd32(e, 8) | ((uint64)e4_rd16(e, 6) << 32);
      for(uint j = 0; j < len; j++)
        e4_free_block(fs, (uint)(start + j));
    } else {
      uint64 child = e4_rd32(e, 4) | ((uint64)e4_rd16(e, 8) << 32);
      if(child && child < fs->blocks_count)
        e4_free_extent_node(fs, (uint)child, depth - 1);
    }
  }
}

// Walk the inode's extent tree and return the physical block containing
// logical block bn, or 0 for a hole.
static uint
e4_bmap(struct inode *ip, uint bn, uchar *scratch)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  uchar root[60];
  uchar *node;
  uint entries, i;

  if(!(ip->ext4_flags & EXT4_EXTENTS_FL)){
    // Legacy direct/single-indirect mapping, for completeness.
    if(bn < 12)
      return ip->ext4_block[bn];
    bn -= 12;
    if(bn < fs->block_size / 4){
      uint ib = ip->ext4_block[12];
      if(ib == 0)
        return 0;
      if(block_read_bytes(fs->dev, ib * fs->block_size, scratch,
                          fs->block_size) < 0)
        return 0;
      return e4_rd32(scratch, bn * 4);
    }
    return 0;
  }

  for(i = 0; i < 15; i++)
    ((uint *)root)[i] = ip->ext4_block[i];
  if(e4_rd16(root, 0) != EXT4_EXT_MAGIC)
    return 0;
  node = root;

  while(e4_rd16(node, 6) > 0){
    entries = e4_rd16(node, 2);
    int chosen = -1;
    for(i = 0; i < entries; i++){
      uchar *e = node + 12 + i * 12;
      if(e4_rd32(e, 0) <= bn)
        chosen = i;
      else
        break;
    }
    if(chosen < 0)
      return 0;
    uchar *e = node + 12 + chosen * 12;
    uint64 leaf = e4_rd32(e, 4) | ((uint64)e4_rd16(e, 8) << 32);
    if(leaf == 0 || leaf >= 0x100000000ULL / fs->block_size)
      return 0;
    if(block_read_bytes(fs->dev, (uint)(leaf * fs->block_size), scratch,
                        fs->block_size) < 0)
      return 0;
    if(e4_rd16(scratch, 0) != EXT4_EXT_MAGIC)
      return 0;
    node = scratch;
  }

  entries = e4_rd16(node, 2);
  for(i = 0; i < entries; i++){
    uchar *e = node + 12 + i * 12;
    uint first = e4_rd32(e, 0);
    uint rawlen = e4_rd16(e, 4);
    uint len, unwritten = 0;
    if(rawlen > 32768){
      unwritten = 1;
      len = rawlen - 32768;
    } else {
      len = rawlen;
    }
    if(bn >= first && bn < first + len){
      if(unwritten)
        return 0;
      uint64 start = e4_rd32(e, 8) | ((uint64)e4_rd16(e, 6) << 32);
      if(start + (bn - first) >= 0x100000000ULL / fs->block_size)
        return 0;
      return (uint)(start + bn - first);
    }
  }
  return 0;
}

static void
e4_fill_inode(struct inode *ip, struct mount *mnt, uchar *di)
{
  uint64 size;
  ushort mode = e4_rd16(di, 0);
  int i;

  ip->fstype = FS_EXT4;
  ip->mnt = mnt;
  ip->ops = &ext4_inode_ops;
  ip->type = e4_mode_to_type(mode);
  ip->major = 0;
  ip->minor = 0;
  ip->nlink = e4_rd16(di, 26);
  size = e4_rd32(di, 4);
  if(ip->type == T_FILE)
    size |= (uint64)e4_rd32(di, 108) << 32;
  ip->size = size > 0xffffffffULL ? 0xffffffffU : (uint)size;
  ip->ext4_flags = e4_rd32(di, 32);
  for(i = 0; i < 15; i++)
    ip->ext4_block[i] = e4_rd32(di, 40 + i * 4);
  __atomic_store_n(&ip->valid, 1, __ATOMIC_RELEASE);
}

static struct inode *
e4_iget(struct mount *mnt, uint inum)
{
  uchar di[128];
  struct inode *ip;

  ip = iget(mnt->dev, inum);
  if(__atomic_load_n(&ip->valid, __ATOMIC_ACQUIRE))
    return ip;

  acquiresleep(&ip->lock);
  if(ip->valid){
    releasesleep(&ip->lock);
    return ip;
  }
  if(e4_read_dinode((struct ext4_fs *)mnt->fs_private, inum, di) < 0)
    goto bad;
  if(!e4_supported_mode(e4_rd16(di, 0)))
    goto bad;
  e4_fill_inode(ip, mnt, di);
  releasesleep(&ip->lock);
  return ip;

bad:
  releasesleep(&ip->lock);
  iput(ip);
  return 0;
}

static void
e4_lcache_free(struct e4_lblock *b)
{
  while(b){
    struct e4_lblock *next = b->next;

    kfree(b);
    b = next;
  }
}

// Return 1 if found, 0 if a valid cache exists but the name is absent, and
// -1 if there is no current cache for this directory.
static int
e4_lcache_try(struct inode *dp, char *name, uint *ino_out)
{
  struct e4_lcache *c;
  struct e4_lblock *b;
  int i, j, found = 0, have = 0;
  uint alias = 0, want = e4_namelen(name);

  acquire(&e4_dcache_lock);
  for(i = 0; i < E4_LCACHE_SLOTS; i++){
    c = &e4_lcache[i];
    if(c->valid && c->dev == dp->dev && c->inum == dp->inum &&
       c->gen == e4_dircache_gen && c->size == dp->size){
      have = 1;
      for(b = c->blocks; b && !found; b = b->next){
        for(j = 0; j < (int)b->n; j++){
          struct e4_lentry *e = &b->ent[j];

          if(e->nl <= DIRSIZ){
            if(e4_nameeq(name, e->name, e->nl)){
              *ino_out = e->ino;
              found = 1;
              break;
            }
          } else if(alias == 0 && want == DIRSIZ &&
                    memcmp(name, e->name, DIRSIZ) == 0){
            alias = e->ino;
          }
        }
      }
      break;
    }
  }
  release(&e4_dcache_lock);
  if(!found && alias){
    *ino_out = alias;
    found = 1;
  }
  return found ? 1 : (have ? 0 : -1);
}

static struct e4_lblock *
e4_lcache_build(struct inode *dp, uint *count_out)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  struct e4_lblock *head = 0, *cur = 0;
  uchar *scratch;
  uint boff, pos, bno, count = 0;
  int fail = 0;

  scratch = kalloc();
  if(scratch == 0)
    return 0;
  for(boff = 0; boff < dp->size; boff += fs->block_size){
    bno = e4_bmap(dp, boff / fs->block_size, scratch);
    if(bno == 0)
      continue;
    if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                        fs->block_size) < 0){
      fail = 1;
      break;
    }
    for(pos = 0; pos < fs->block_size; ){
      uint ino = e4_rd32(scratch, pos);
      uint rec = e4_rd16(scratch, pos + 4);
      uint nl = scratch[pos + 6];
      struct e4_lentry *e;
      uint clen;

      if(rec < 8 || pos + rec > fs->block_size)
        break;
      if(ino != 0){
        if(count >= E4_LCACHE_MAX){
          fail = 1;
          break;
        }
        if(cur == 0 || cur->n == E4_LBLOCK_ENTS){
          struct e4_lblock *nb = kalloc();

          if(nb == 0){
            fail = 1;
            break;
          }
          memset(nb, 0, sizeof(*nb));
          if(head == 0)
            head = nb;
          else
            cur->next = nb;
          cur = nb;
        }
        e = &cur->ent[cur->n];
        e->ino = ino;
        e->nl = nl;
        clen = nl > DIRSIZ ? DIRSIZ : nl;
        memmove(e->name, scratch + pos + 8, clen);
        e->name[clen] = 0;
        cur->n++;
        count++;
      }
      pos += rec;
    }
    if(fail)
      break;
  }
  kfree(scratch);
  if(fail){
    e4_lcache_free(head);
    return 0;
  }
  *count_out = count;
  return head;
}

static void
e4_lcache_install(struct inode *dp, struct e4_lblock *blocks, uint count)
{
  struct e4_lblock *old = 0;
  int i, slot = -1, empty = -1;

  acquire(&e4_dcache_lock);
  for(i = 0; i < E4_LCACHE_SLOTS; i++){
    if(e4_lcache[i].dev == dp->dev && e4_lcache[i].inum == dp->inum){
      slot = i;
      break;
    }
    if(!e4_lcache[i].valid && empty < 0)
      empty = i;
  }
  if(slot < 0)
    slot = empty >= 0 ? empty : (int)(dp->inum % E4_LCACHE_SLOTS);
  old = e4_lcache[slot].blocks;
  e4_lcache[slot].dev = dp->dev;
  e4_lcache[slot].inum = dp->inum;
  e4_lcache[slot].size = dp->size;
  e4_lcache[slot].gen = e4_dircache_gen;
  e4_lcache[slot].blocks = blocks;
  e4_lcache[slot].count = count;
  e4_lcache[slot].valid = 1;
  release(&e4_dcache_lock);
  if(old)
    e4_lcache_free(old);
}

static struct inode *
e4_lookup(struct inode *dp, char *name)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *scratch;
  struct inode *ret = 0;
  uint alias = 0, boff, pos;
  int want = e4_namelen(name);
  struct e4_lblock *blocks;
  uint lcount, ino;
  int c;

  if(dp->type != T_DIR)
    return 0;
  c = e4_lcache_try(dp, name, &ino);
  if(c == 1)
    return e4_iget(dp->mnt, ino);
  if(c == 0)
    return 0;
  blocks = e4_lcache_build(dp, &lcount);
  if(blocks != 0){
    e4_lcache_install(dp, blocks, lcount);
    c = e4_lcache_try(dp, name, &ino);
    if(c == 1)
      return e4_iget(dp->mnt, ino);
    if(c == 0)
      return 0;
  }
  scratch = kalloc();
  if(scratch == 0)
    return 0;

  for(boff = 0; boff < dp->size; boff += fs->block_size){
    uint bno = e4_bmap(dp, boff / fs->block_size, scratch);
    if(bno == 0)
      continue;
    if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                        fs->block_size) < 0)
      break;
    for(pos = 0; pos < fs->block_size; ){
      uint ino = e4_rd32(scratch, pos);
      uint rec = e4_rd16(scratch, pos + 4);
      uint nl = scratch[pos + 6];
      if(rec < 8 || pos + rec > fs->block_size)
        break;
      if(ino != 0){
        if(nl <= DIRSIZ){
          if(e4_nameeq(name, (char *)scratch + pos + 8, nl)){
            ret = e4_iget(dp->mnt, ino);
            break;
          }
        } else if(alias == 0 && want == DIRSIZ &&
                  memcmp(name, scratch + pos + 8, DIRSIZ) == 0){
          alias = ino;
        }
      }
      pos += rec;
    }
    if(ret != 0)
      break;
  }
  kfree(scratch);
  if(ret == 0 && alias != 0)
    ret = e4_iget(dp->mnt, alias);
  return ret;
}

static void
e4_put_dirent(uchar *blk, uint pos, uint rec, uint ino, char *name,
              uint nl, uint ftype)
{
  e4_wr32(blk, pos, ino);
  e4_wr16(blk, pos + 4, rec);
  blk[pos + 6] = nl;
  blk[pos + 7] = ftype;
  if(nl)
    memmove(blk + pos + 8, name, nl);
}

static int
e4_dir_find(struct inode *dp, char *name, uint *ino_out, uint *lb_out,
            uint *pos_out)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *scratch;
  uint alias_ino = 0, alias_blk = 0, alias_pos = 0, alias_off = 0;
  uint want = e4_namelen(name);
  uint boff, pos, bno;

  if(dp->type != T_DIR)
    return -1;
  scratch = kalloc();
  if(scratch == 0)
    return -1;
  for(boff = 0; boff < dp->size; boff += fs->block_size){
    bno = e4_bmap(dp, boff / fs->block_size, scratch);
    if(bno == 0)
      continue;
    if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                        fs->block_size) != fs->block_size)
      break;
    for(pos = 0; pos < fs->block_size; ){
      uint ino = e4_rd32(scratch, pos);
      uint rec = e4_rd16(scratch, pos + 4);
      uint nl = scratch[pos + 6];
      if(rec < 8 || pos + rec > fs->block_size)
        break;
      if(ino != 0){
        if(nl <= DIRSIZ){
          if(e4_nameeq(name, (char *)scratch + pos + 8, nl)){
            *ino_out = ino;
            if(lb_out)
              *lb_out = bno;
            if(pos_out)
              *pos_out = pos;
            kfree(scratch);
            return 0;
          }
        } else if(alias_ino == 0 && want == DIRSIZ &&
                  memcmp(name, scratch + pos + 8, DIRSIZ) == 0){
          alias_ino = ino;
          alias_blk = bno;
          alias_off = boff;
          alias_pos = pos;
        }
      }
      pos += rec;
    }
  }
  kfree(scratch);
  if(alias_ino != 0){
    *ino_out = alias_ino;
    if(lb_out)
      *lb_out = alias_blk;
    if(pos_out)
      *pos_out = alias_pos;
    (void)alias_off;
    return 0;
  }
  return -1;
}

static int
e4_dir_empty(struct inode *dp)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *scratch;
  uint boff, pos, bno;

  scratch = kalloc();
  if(scratch == 0)
    return 0;
  for(boff = 0; boff < dp->size; boff += fs->block_size){
    bno = e4_bmap(dp, boff / fs->block_size, scratch);
    if(bno == 0)
      continue;
    if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                        fs->block_size) != fs->block_size)
      break;
    for(pos = 0; pos < fs->block_size; ){
      uint ino = e4_rd32(scratch, pos);
      uint rec = e4_rd16(scratch, pos + 4);
      uint nl = scratch[pos + 6];
      char *n = (char *)scratch + pos + 8;
      if(rec < 8 || pos + rec > fs->block_size)
        break;
      if(ino != 0 && !(nl == 1 && n[0] == '.') &&
          !(nl == 2 && n[0] == '.' && n[1] == '.')){
        kfree(scratch);
        return 0;
      }
      pos += rec;
    }
  }
  kfree(scratch);
  return 1;
}

static int
e4_dir_remove(struct inode *dp, char *name)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *scratch;
  uint ino, bno, pos;

  e4_dircache_changed();
  if(e4_dir_find(dp, name, &ino, &bno, &pos) < 0)
    return -1;
  scratch = kalloc();
  if(scratch == 0)
    return -1;
  if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                      fs->block_size) != fs->block_size){
    kfree(scratch);
    return -1;
  }
  e4_wr32(scratch, pos, 0);
  if(block_write_bytes(fs->dev, bno * fs->block_size, scratch,
                       fs->block_size) != fs->block_size){
    kfree(scratch);
    return -1;
  }
  kfree(scratch);
  return 0;
}

static int
e4_dir_add(struct inode *dp, char *name, uint ino, uint ftype)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *blk, *meta;
  uint nl = e4_namelen(name);
  uint need = e4_align4(8 + nl);
  uint boff, pos, bno, lblock;

  e4_dircache_changed();
  if(dp->type != T_DIR || nl == 0)
    return -1;
  blk = kalloc();
  meta = kalloc();
  if(blk == 0 || meta == 0){
    if(blk)
      kfree(blk);
    if(meta)
      kfree(meta);
    return -1;
  }

  for(boff = 0; boff < dp->size; boff += fs->block_size){
    lblock = boff / fs->block_size;
    bno = e4_bmap(dp, lblock, meta);
    if(bno == 0)
      continue;
    if(block_read_bytes(fs->dev, bno * fs->block_size, blk,
                        fs->block_size) != fs->block_size)
      continue;
    for(pos = 0; pos < fs->block_size; ){
      uint eino = e4_rd32(blk, pos);
      uint rec = e4_rd16(blk, pos + 4);
      uint enl = blk[pos + 6];
      if(rec < 8 || pos + rec > fs->block_size)
        break;
      if(eino == 0){
        if(rec >= need){
          e4_put_dirent(blk, pos, rec, ino, name, nl, ftype);
          if(block_write_bytes(fs->dev, bno * fs->block_size, blk,
                               fs->block_size) == fs->block_size){
            kfree(blk);
            kfree(meta);
            return 0;
          }
          kfree(blk);
          kfree(meta);
          return -1;
        }
      } else {
        uint used = e4_align4(8 + enl);
        if(used <= rec && rec - used >= need){
          e4_wr16(blk, pos + 4, used);
          e4_put_dirent(blk, pos + used, rec - used, ino, name, nl, ftype);
          if(block_write_bytes(fs->dev, bno * fs->block_size, blk,
                               fs->block_size) == fs->block_size){
            kfree(blk);
            kfree(meta);
            return 0;
          }
          kfree(blk);
          kfree(meta);
          return -1;
        }
      }
      pos += rec;
    }
  }

  if(dp->ext4_flags & EXT4_EXTENTS_FL){
    kfree(blk);
    kfree(meta);
    return -1;
  }
  lblock = dp->size / fs->block_size;
  bno = e4_legacy_get(dp, lblock, meta, 1);
  if(bno == 0){
    kfree(blk);
    kfree(meta);
    return -1;
  }
  memset(blk, 0, fs->block_size);
  e4_put_dirent(blk, 0, fs->block_size, ino, name, nl, ftype);
  if(block_write_bytes(fs->dev, bno * fs->block_size, blk,
                       fs->block_size) != fs->block_size){
    kfree(blk);
    kfree(meta);
    return -1;
  }
  dp->size += fs->block_size;
  e4_sync_inode(dp);
  kfree(blk);
  kfree(meta);
  return 0;
}

static void
e4_init_dir_block(uchar *blk, uint blocksize, uint self, uint parent)
{
  memset(blk, 0, blocksize);
  e4_wr32(blk, 0, self);
  e4_wr16(blk, 4, 12);
  blk[6] = 1;
  blk[7] = EXT4_FT_DIR;
  blk[8] = '.';
  e4_wr32(blk, 12, parent);
  e4_wr16(blk, 16, blocksize - 12);
  blk[18] = 2;
  blk[19] = EXT4_FT_DIR;
  blk[20] = '.';
  blk[21] = '.';
}

static int
e4_make_inode(struct ext4_fs *fs, uint ino, short type, uint nlink, uint size,
              uint firstblk)
{
  uchar di[128];

  memset(di, 0, sizeof(di));
  if(type == T_DIR)
    e4_wr16(di, 0, EXT4_S_IFDIR | 0777);
  else
    e4_wr16(di, 0, EXT4_S_IFREG | 0666);
  e4_wr16(di, 26, nlink);
  e4_wr32(di, 4, size);
  if(firstblk)
    e4_wr32(di, 40, firstblk);
  return e4_write_dinode(fs, ino, di);
}

static struct inode *
e4_create(struct inode *dp, char *name, short type, short major, short minor)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  struct inode *ip;
  uchar *blk;
  uint ino, dblk = 0;
  int isdir;

  (void)major;
  (void)minor;
  if(dp->type != T_DIR || (type != T_FILE && type != T_DIR))
    return 0;
  isdir = (type == T_DIR);

  ino = e4_alloc_inode(fs);
  if(ino == 0)
    return 0;
  if(isdir){
    dblk = e4_alloc_block(fs);
    if(dblk == 0){
      e4_free_inode(fs, ino);
      return 0;
    }
    if(e4_make_inode(fs, ino, type, 2, fs->block_size, dblk) < 0){
      e4_free_block(fs, dblk);
      e4_free_inode(fs, ino);
      return 0;
    }
    blk = kalloc();
    if(blk == 0){
      e4_free_block(fs, dblk);
      e4_free_inode(fs, ino);
      return 0;
    }
    e4_init_dir_block(blk, fs->block_size, ino, dp->inum);
    if(block_write_bytes(fs->dev, dblk * fs->block_size, blk,
                         fs->block_size) != fs->block_size){
      kfree(blk);
      e4_free_block(fs, dblk);
      e4_free_inode(fs, ino);
      return 0;
    }
    kfree(blk);
  } else {
    if(e4_make_inode(fs, ino, type, 1, 0, 0) < 0){
      e4_free_inode(fs, ino);
      return 0;
    }
  }

  if(e4_dir_add(dp, name, ino, isdir ? EXT4_FT_DIR : EXT4_FT_REG_FILE) < 0){
    if(isdir)
      e4_free_block(fs, dblk);
    e4_free_inode(fs, ino);
    return 0;
  }
  if(isdir){
    dp->nlink++;
    e4_sync_inode(dp);
  }

  ip = e4_iget(dp->mnt, ino);
  if(ip == 0){
    if(isdir)
      e4_free_block(fs, dblk);
    e4_free_inode(fs, ino);
    return 0;
  }
  return ip;
}

static int
e4_link(struct inode *ip, struct inode *dp, char *name)
{
  uint ino;

  if(ip->type == T_DIR || dp->type != T_DIR)
    return -1;
  if(e4_dir_find(dp, name, &ino, 0, 0) == 0)
    return -1;
  if(e4_dir_add(dp, name, ip->inum,
                ip->type == T_DIR ? EXT4_FT_DIR : EXT4_FT_REG_FILE) < 0)
    return -1;
  ip->nlink++;
  e4_sync_inode(ip);
  return 0;
}

static int
e4_unlink(struct inode *dp, char *name)
{
  struct inode *ip;
  int isdir;

  if(dp->type != T_DIR)
    return -1;
  if((name[0] == '.' && name[1] == 0) ||
     (name[0] == '.' && name[1] == '.' && name[2] == 0))
    return -1;
  ip = e4_lookup(dp, name);
  if(ip == 0)
    return -1;
  isdir = (ip->type == T_DIR);
  if(isdir && !e4_dir_empty(ip)){
    iput(ip);
    return -1;
  }
  if(e4_dir_remove(dp, name) < 0){
    iput(ip);
    return -1;
  }
  if(isdir){
    if(dp->nlink > 0)
      dp->nlink--;
    e4_sync_inode(dp);
    ip->nlink = 0;
  } else {
    if(ip->nlink > 0)
      ip->nlink--;
  }
  e4_sync_inode(ip);
  iput(ip);
  return 0;
}

// rename：在目标父目录加新目录项指向同一个 inode，再删旧项；
// 目录跨父目录移动时调整两边 nlink 并把被移目录里的 ".." 改指向新父目录。
static int
e4_rename(struct inode *dp, char *oldname, struct inode *dp2, char *newname)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  struct inode *ip, *victim;
  int isdir, ftype;

  if(dp->type != T_DIR || dp2->type != T_DIR)
    return -1;
  if((oldname[0] == '.' && (oldname[1] == 0 ||
      (oldname[1] == '.' && oldname[2] == 0))) ||
     (newname[0] == '.' && (newname[1] == 0 ||
      (newname[1] == '.' && newname[2] == 0))))
    return -1;

  ip = e4_lookup(dp, oldname);
  if(ip == 0)
    return -1;
  isdir = (ip->type == T_DIR);
  ftype = isdir ? EXT4_FT_DIR : EXT4_FT_REG_FILE;

  // 目标已存在：同 inode 直接成功；否则按 Linux 语义先删掉目标
  //（目录必须为空，否则 e4_unlink 会失败）。
  victim = e4_lookup(dp2, newname);
  if(victim){
    int same = (victim->inum == ip->inum);
    iput(victim);
    if(same){
      iput(ip);
      return 0;
    }
    if(e4_unlink(dp2, newname) < 0){
      iput(ip);
      return -1;
    }
  }

  if(e4_dir_add(dp2, newname, ip->inum, ftype) < 0){
    iput(ip);
    return -1;
  }
  if(e4_dir_remove(dp, oldname) < 0){
    e4_dir_remove(dp2, newname);
    iput(ip);
    return -1;
  }

  if(isdir && dp != dp2){
    uint ino, bno, pos;
    if(dp->nlink > 0)
      dp->nlink--;
    dp2->nlink++;
    e4_sync_inode(dp);
    e4_sync_inode(dp2);
    if(e4_dir_find(ip, "..", &ino, &bno, &pos) == 0){
      uchar *blk2 = kalloc();
      if(blk2){
        if(block_read_bytes(fs->dev, bno * fs->block_size, blk2,
                            fs->block_size) == fs->block_size){
          e4_wr32(blk2, pos, dp2->inum);
          block_write_bytes(fs->dev, bno * fs->block_size, blk2,
                            fs->block_size);
        }
        kfree(blk2);
      }
    }
  }
  e4_sync_inode(ip);
  iput(ip);
  return 0;
}

static int
e4_readi(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  struct dirent xde;
  uchar *scratch;
  uint tot, m, bno, want, seen, pos, boff;
  uint start_boff, start_pos, start_seen;

  if(ip->type == T_DIR){
    if(n < sizeof(xde) || off % sizeof(xde) != 0)
      return 0;
    scratch = kalloc();
    if(scratch == 0)
      return -1;
    want = off / sizeof(xde);
    if(!e4_dircache_lookup(ip, want, &start_boff, &start_pos, &start_seen) ||
       start_boff >= ip->size || start_pos > fs->block_size){
      start_boff = 0;
      start_pos = 0;
      start_seen = 0;
    }
    seen = start_seen;
    for(boff = start_boff; boff < ip->size; boff += fs->block_size){
      bno = e4_bmap(ip, boff / fs->block_size, scratch);
      if(bno == 0)
        continue;
      if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                          fs->block_size) < 0){
        kfree(scratch);
        return -1;
      }
      for(pos = boff == start_boff ? start_pos : 0; pos < fs->block_size; ){
        uint ino = e4_rd32(scratch, pos);
        uint rec = e4_rd16(scratch, pos + 4);
        uint nl = scratch[pos + 6];
        if(rec < 8 || pos + rec > fs->block_size)
          break;
        if(ino != 0){
          if(seen == want){
            memset(&xde, 0, sizeof(xde));
            xde.inum = ino;
            if(nl > DIRSIZ)
              nl = DIRSIZ;
            memmove(xde.name, scratch + pos + 8, nl);
            if(either_copyout(user_dst, dst, (char *)&xde,
                              sizeof(xde)) < 0){
              kfree(scratch);
              return -1;
            }
            e4_dircache_store(ip, boff, pos + rec, want + 1);
            kfree(scratch);
            return sizeof(xde);
          }
          seen++;
        }
        pos += rec;
      }
    }
    kfree(scratch);
    return 0;
  }

  if(off > ip->size || off + n < off)
    return 0;
  if(off + n > ip->size)
    n = ip->size - off;
  scratch = kalloc();
  if(scratch == 0)
    return -1;

  for(tot = 0; tot < n; tot += m, off += m, dst += m){
    bno = e4_bmap(ip, off / fs->block_size, scratch);
    m = e4_min(n - tot, fs->block_size - off % fs->block_size);
    if(bno == 0){
      memset(scratch, 0, fs->block_size);
    } else if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                               fs->block_size) < 0){
      kfree(scratch);
      return -1;
    }
    if(either_copyout(user_dst, dst, scratch + off % fs->block_size, m) < 0){
      kfree(scratch);
      return -1;
    }
  }
  kfree(scratch);
  return tot;
}

static int
e4_writei(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  uchar *data, *meta;
  uint bno, m, tot;
  int isext;

  if(ip->type != T_FILE)
    return -1;
  if(n == 0)
    return 0;
  if((uint64)off + n > 0xffffffffULL)
    return -1;
  isext = (ip->ext4_flags & EXT4_EXTENTS_FL) != 0;
  data = kalloc();
  meta = kalloc();
  if(data == 0 || meta == 0){
    if(data)
      kfree(data);
    if(meta)
      kfree(meta);
    return -1;
  }

  for(tot = 0; tot < n; ){
    uint boff = (off + tot) % fs->block_size;
    uint bn = (off + tot) / fs->block_size;

    m = e4_min(n - tot, fs->block_size - boff);
    if(isext)
      bno = e4_bmap(ip, bn, meta);
    else
      bno = e4_legacy_get(ip, bn, meta, 1);
    if(bno == 0)
      break;
    if(block_read_bytes(fs->dev, bno * fs->block_size, data,
                        fs->block_size) != fs->block_size)
      break;
    if(either_copyin(data + boff, user_src, src + tot, m) < 0)
      break;
    if(block_write_bytes(fs->dev, bno * fs->block_size, data,
                         fs->block_size) != fs->block_size)
      break;
    tot += m;
  }
  if(tot > 0){
    uint64 newsize = (uint64)off + tot;
    if(newsize > ip->size)
      ip->size = (uint)newsize;
    e4_sync_inode(ip);
  }
  kfree(data);
  kfree(meta);
  return tot == 0 ? -1 : (int)tot;
}

static void
e4_itrunc(struct inode *ip)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;

  if(ip->ext4_flags & EXT4_EXTENTS_FL){
    uchar root[60];
    memmove(root, ip->ext4_block, sizeof(root));
    e4_free_extent_root(fs, root);
  } else {
    e4_free_legacy_map(ip);
  }
  ip->size = 0;
  ip->ext4_flags = 0;
  memset(ip->ext4_block, 0, sizeof(ip->ext4_block));
  e4_sync_inode(ip);
  if(ip->nlink == 0)
    e4_free_inode(fs, ip->inum);
}

static void
e4_stati(struct inode *ip, struct stat *st)
{
  st->dev = ip->dev;
  st->ino = ip->inum;
  st->type = ip->type;
  st->nlink = ip->nlink;
  st->size = ip->size;
}

static int
e4_mount(struct mount *mnt)
{
  uchar sb[1024];
  uint block_size, inode_size, desc_size;

  e4_dircache_init();
  if(ext4fs.used)
    return -1;
  if(block_read_bytes(mnt->dev, EXT4_SUPER_OFFSET, sb, sizeof(sb)) < 0)
    return -1;
  if(e4_rd16(sb, 56) != EXT4_SUPER_MAGIC)
    return -1;

  block_size = 1024U << e4_rd32(sb, 24);
  if(block_size < 1024 || block_size > PGSIZE ||
     (block_size & (block_size - 1)) != 0)
    return -1;
  inode_size = e4_rd16(sb, 88);
  if(inode_size == 0)
    inode_size = 128;
  if(inode_size < 128 || inode_size > block_size)
    return -1;
  desc_size = e4_rd16(sb, 254);
  if(desc_size < 32)
    desc_size = 32;
  if(desc_size > 64)
    return -1;

  memset(&ext4fs, 0, sizeof(ext4fs));
  ext4fs.used = 1;
  ext4fs.dev = mnt->dev;
  ext4fs.block_size = block_size;
  ext4fs.inode_size = inode_size;
  ext4fs.desc_size = desc_size;
  ext4fs.first_data_block = e4_rd32(sb, 20);
  ext4fs.blocks_per_group = e4_rd32(sb, 32);
  ext4fs.inodes_per_group = e4_rd32(sb, 40);
  ext4fs.blocks_count = e4_rd32(sb, 4);
  ext4fs.inodes_count = e4_rd32(sb, 0);
  ext4fs.feature_incompat = e4_rd32(sb, 96);
  if(ext4fs.blocks_per_group == 0 || ext4fs.inodes_per_group == 0 ||
     ext4fs.inodes_count == 0 || ext4fs.blocks_count == 0){
    memset(&ext4fs, 0, sizeof(ext4fs));
    return -1;
  }
  ext4fs.groups = (ext4fs.blocks_count + ext4fs.blocks_per_group - 1) /
                  ext4fs.blocks_per_group;

  mnt->fs_private = &ext4fs;
  mnt->root = e4_iget(mnt, EXT4_ROOT_INO);
  if(mnt->root == 0 || mnt->root->type != T_DIR){
    if(mnt->root)
      iput(mnt->root);
    mnt->root = 0;
    memset(&ext4fs, 0, sizeof(ext4fs));
    mnt->fs_private = 0;
    return -1;
  }
  return 0;
}

static void
e4_unmount(struct mount *mnt)
{
  memset(&ext4fs, 0, sizeof(ext4fs));
  mnt->fs_private = 0;
}

static struct inode_ops ext4_inode_ops = {
  .read = e4_readi,
  .write = e4_writei,
  .stat = e4_stati,
  .trunc = e4_itrunc,
  .lookup = e4_lookup,
  .create = e4_create,
  .unlink = e4_unlink,
  .link = e4_link,
  .rename = e4_rename,
};

static struct fs_ops ext4_fs_ops = {
  .mount = e4_mount,
  .unmount = e4_unmount,
};

struct fs_ops *
ext4_get_fs_ops(void)
{
  return &ext4_fs_ops;
}
