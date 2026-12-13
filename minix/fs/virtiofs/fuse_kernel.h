/*
 * FUSE kernel protocol, version 7.31: the subset that VIRTIOFS uses.
 *
 * The structure layouts follow the Linux header include/uapi/linux/fuse.h,
 * which is available under the BSD-2-Clause license. All fields are in
 * little-endian byte order, which is the native order of the supported CPUs.
 *
 * The values of open flags, errno values and similar constants are the Linux
 * values, because the virtiofs device implements Linux semantics. See
 * proto.c for the translation to and from the MINIX values.
 */

#ifndef _VIRTIOFS_FUSE_KERNEL_H
#define _VIRTIOFS_FUSE_KERNEL_H

#include <sys/types.h>

#define FUSE_KERNEL_VERSION		7
#define FUSE_KERNEL_MINOR_VERSION	31
#define FUSE_ROOT_ID			1

enum fuse_opcode {
	FUSE_LOOKUP		= 1,
	FUSE_FORGET		= 2,	/* no reply */
	FUSE_GETATTR		= 3,
	FUSE_SETATTR		= 4,
	FUSE_MKDIR		= 9,
	FUSE_UNLINK		= 10,
	FUSE_RMDIR		= 11,
	FUSE_RENAME		= 12,
	FUSE_OPEN		= 14,
	FUSE_READ		= 15,
	FUSE_WRITE		= 16,
	FUSE_STATFS		= 17,
	FUSE_RELEASE		= 18,
	FUSE_INIT		= 26,
	FUSE_OPENDIR		= 27,
	FUSE_READDIR		= 28,
	FUSE_RELEASEDIR		= 29,
	FUSE_CREATE		= 35,
	FUSE_DESTROY		= 38
};

/* Bits in fuse_setattr_in.valid */
#define FATTR_MODE		(1 << 0)
#define FATTR_SIZE		(1 << 3)
#define FATTR_ATIME		(1 << 4)
#define FATTR_MTIME		(1 << 5)
#define FATTR_FH		(1 << 6)
#define FATTR_CTIME		(1 << 10)

/* Linux open(2) flags, as the device expects them. */
#define LINUX_O_RDONLY		00000000
#define LINUX_O_WRONLY		00000001
#define LINUX_O_RDWR		00000002
#define LINUX_O_CREAT		00000100
#define LINUX_O_EXCL		00000200
#define LINUX_O_TRUNC		00001000
#define LINUX_O_APPEND		00002000

struct fuse_attr {
	u64_t	ino;
	u64_t	size;
	u64_t	blocks;
	u64_t	atime;
	u64_t	mtime;
	u64_t	ctime;
	u32_t	atimensec;
	u32_t	mtimensec;
	u32_t	ctimensec;
	u32_t	mode;
	u32_t	nlink;
	u32_t	uid;
	u32_t	gid;
	u32_t	rdev;
	u32_t	blksize;
	u32_t	flags;
};

struct fuse_kstatfs {
	u64_t	blocks;
	u64_t	bfree;
	u64_t	bavail;
	u64_t	files;
	u64_t	ffree;
	u32_t	bsize;
	u32_t	namelen;
	u32_t	frsize;
	u32_t	padding;
	u32_t	spare[6];
};

struct fuse_in_header {
	u32_t	len;
	u32_t	opcode;
	u64_t	unique;
	u64_t	nodeid;
	u32_t	uid;
	u32_t	gid;
	u32_t	pid;
	u32_t	padding;
};

struct fuse_out_header {
	u32_t	len;
	i32_t	error;		/* zero or a negative Linux errno value */
	u64_t	unique;
};

struct fuse_init_in {
	u32_t	major;
	u32_t	minor;
	u32_t	max_readahead;
	u32_t	flags;
};

struct fuse_init_out {
	u32_t	major;
	u32_t	minor;
	u32_t	max_readahead;
	u32_t	flags;
	u16_t	max_background;
	u16_t	congestion_threshold;
	u32_t	max_write;
	u32_t	time_gran;
	u16_t	max_pages;
	u16_t	map_alignment;
	u32_t	unused[8];
};

struct fuse_entry_out {
	u64_t	nodeid;
	u64_t	generation;
	u64_t	entry_valid;	/* cache timeout for the name, seconds */
	u64_t	attr_valid;
	u32_t	entry_valid_nsec;
	u32_t	attr_valid_nsec;
	struct fuse_attr attr;
};

struct fuse_forget_in {
	u64_t	nlookup;
};

struct fuse_getattr_in {
	u32_t	getattr_flags;
	u32_t	dummy;
	u64_t	fh;
};

struct fuse_attr_out {
	u64_t	attr_valid;
	u32_t	attr_valid_nsec;
	u32_t	dummy;
	struct fuse_attr attr;
};

struct fuse_setattr_in {
	u32_t	valid;
	u32_t	padding;
	u64_t	fh;
	u64_t	size;
	u64_t	lock_owner;
	u64_t	atime;
	u64_t	mtime;
	u64_t	ctime;
	u32_t	atimensec;
	u32_t	mtimensec;
	u32_t	ctimensec;
	u32_t	mode;
	u32_t	unused4;
	u32_t	uid;
	u32_t	gid;
	u32_t	unused5;
};

struct fuse_mkdir_in {
	u32_t	mode;
	u32_t	umask;
};

struct fuse_rename_in {
	u64_t	newdir;
};

struct fuse_open_in {
	u32_t	flags;
	u32_t	unused;
};

struct fuse_create_in {
	u32_t	flags;
	u32_t	mode;
	u32_t	umask;
	u32_t	padding;
};

struct fuse_open_out {
	u64_t	fh;
	u32_t	open_flags;
	u32_t	padding;
};

struct fuse_release_in {
	u64_t	fh;
	u32_t	flags;
	u32_t	release_flags;
	u64_t	lock_owner;
};

struct fuse_read_in {
	u64_t	fh;
	u64_t	offset;
	u32_t	size;
	u32_t	read_flags;
	u64_t	lock_owner;
	u32_t	flags;
	u32_t	padding;
};

struct fuse_write_in {
	u64_t	fh;
	u64_t	offset;
	u32_t	size;
	u32_t	write_flags;
	u64_t	lock_owner;
	u32_t	flags;
	u32_t	padding;
};

struct fuse_write_out {
	u32_t	size;
	u32_t	padding;
};

struct fuse_statfs_out {
	struct fuse_kstatfs st;
};

struct fuse_dirent {
	u64_t	ino;
	u64_t	off;
	u32_t	namelen;
	u32_t	type;
	char	name[];
};

#define FUSE_DIRENT_ALIGN(x) \
	(((x) + sizeof(u64_t) - 1) & ~(sizeof(u64_t) - 1))
#define FUSE_NAME_OFFSET	offsetof(struct fuse_dirent, name)

#endif /* _VIRTIOFS_FUSE_KERNEL_H */
