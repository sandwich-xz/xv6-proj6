// SPDX-License-Identifier: BSD-2-Clause
//
// Minimal read-only EXT4 backend for the official test disk.
// Supports 4 KiB blocks, group descriptors with 64-bit fields, and extent
// trees.  Directory entries are presented in the xv6 struct dirent format;
// names longer than DIRSIZ are matched by their DIRSIZ prefix, like ext2.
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
};

static struct ext4_fs ext4fs;
static struct inode_ops ext4_inode_ops;
static struct fs_ops ext4_fs_ops;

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

// inum -> raw on-disk inode bytes (128 bytes is enough for every field we use).
static int
e4_read_dinode(struct ext4_fs *fs, uint inum, uchar *di)
{
  uint group, index, gdt_off;
  uchar gd[64];
  uint64 inode_table, off;

  if(inum == 0 || inum > fs->inodes_count)
    return -1;
  group = (inum - 1) / fs->inodes_per_group;
  index = (inum - 1) % fs->inodes_per_group;
  if(group >= (fs->blocks_count + fs->blocks_per_group - 1) /
                  fs->blocks_per_group)
    return -1;

  gdt_off = (uint)(((uint64)fs->first_data_block + 1) * fs->block_size +
                   (uint64)group * fs->desc_size);
  if(block_read_bytes(fs->dev, gdt_off, gd, sizeof(gd)) < 0)
    return -1;

  inode_table = e4_rd32(gd, 8);
  if(fs->desc_size > 32 && (fs->feature_incompat & EXT4_FEATURE_INCOMPAT_64BIT))
    inode_table |= (uint64)e4_rd32(gd, 40) << 32;

  off = inode_table * fs->block_size + (uint64)index * fs->inode_size;
  if(off + 128 > (uint64)0x100000000ULL)
    return -1;
  return block_read_bytes(fs->dev, (uint)off, di, 128) == 128 ? 0 : -1;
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

static struct inode *
e4_lookup(struct inode *dp, char *name)
{
  struct ext4_fs *fs = (struct ext4_fs *)dp->mnt->fs_private;
  uchar *scratch;
  struct inode *ret = 0;
  uint alias = 0, boff, pos;
  int want = e4_namelen(name);

  if(dp->type != T_DIR)
    return 0;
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

static int
e4_readi(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  struct ext4_fs *fs = (struct ext4_fs *)ip->mnt->fs_private;
  struct dirent xde;
  uchar *scratch;
  uint tot, m, bno, want, seen, pos, boff;

  if(ip->type == T_DIR){
    if(n < sizeof(xde) || off % sizeof(xde) != 0)
      return 0;
    scratch = kalloc();
    if(scratch == 0)
      return -1;
    want = off / sizeof(xde);
    seen = 0;
    for(boff = 0; boff < ip->size; boff += fs->block_size){
      bno = e4_bmap(ip, boff / fs->block_size, scratch);
      if(bno == 0)
        continue;
      if(block_read_bytes(fs->dev, bno * fs->block_size, scratch,
                          fs->block_size) < 0){
        kfree(scratch);
        return -1;
      }
      for(pos = 0; pos < fs->block_size; ){
        uint ino = e4_rd32(scratch, pos);
        uint rec = e4_rd16(scratch, pos + 4);
        uint nl = scratch[pos + 6];
        if(rec < 8 || pos + rec > fs->block_size)
          break;
        if(ino != 0){
          if(seen++ == want){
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
            kfree(scratch);
            return sizeof(xde);
          }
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
  (void)ip;
  (void)user_src;
  (void)src;
  (void)off;
  (void)n;
  return -1;
}

static void
e4_itrunc(struct inode *ip)
{
  (void)ip;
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
  .create = 0,
  .unlink = 0,
  .link = 0,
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
