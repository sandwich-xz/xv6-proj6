#include "vfs.h"

struct sock;

struct file {
  enum { FD_NONE, FD_PIPE, FD_INODE, FD_DEVICE, FD_SOCK } type;
  int ref; // reference count
  char readable;
  char writable;
  char cloexec;   // close-on-exec
  char nonblock;  // O_NONBLOCK (Linux file status flag)
  struct pipe *pipe; // FD_PIPE
  struct inode *ip;  // FD_INODE and FD_DEVICE
  uint off;          // FD_INODE
  short major;       // FD_DEVICE
  struct sock *sock; // FD_SOCK
};

#define major(dev)  ((dev) >> 16 & 0xFFFF)
#define minor(dev)  ((dev) & 0xFFFF)
#define	mkdev(m,n)  ((uint)((m)<<16| (n)))

// in-memory copy of an inode
struct inode {
  uint dev;           // Device number
  uint inum;          // Inode number
  int ref;            // Reference count
  struct sleeplock lock; // protects everything below here
  int valid;          // inode has been read from disk?

  enum fs_type fstype;      // file system type
  struct mount *mnt;        // mount instance
  struct inode_ops *ops;    // inode operation table

  short type;         // copy of disk inode
  short major;
  short minor;
  short nlink;
  uint size;
  uint addrs[NDIRECT+2];   // +1: xv6 single indirect; +2: ext2 double indirect
  uint ext4_block[15];     // raw ext4 i_block (extent tree root)
  uint ext4_flags;         // raw ext4 i_flags
};

// map major device number to device functions.
struct devsw {
  int (*read)(int, uint64, int);
  int (*write)(int, uint64, int);
};

extern struct devsw devsw[];

#define CONSOLE 1
#define URANDOM 2
#define NULLDEV 3
#define RTC 4   // busybox hwclock 读时间（ioctl RTC_RD_TIME）
#define ZERO 5  // /dev/zero：lmbench lat_syscall read 读取
