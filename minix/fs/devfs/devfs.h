#ifndef _DEVFS_DEVFS_H
#define _DEVFS_DEVFS_H

#include <minix/drivers.h>
#include <minix/vtreefs.h>
#include <minix/ds.h>
#include <minix/dmap.h>
#include <sys/stat.h>
#include <assert.h>

/* A node that devfs adds when a driver serves the major of the node. */
struct rule {
	int		r_major;
	int		r_minor;
	mode_t		r_mode;		/* type and permissions */
	uid_t		r_uid;
	gid_t		r_gid;
	int		r_always;	/* VFS serves the major: always add */
	const char	*r_name;	/* path below /dev */
	const char	*r_link;	/* the target of a link, else NULL */
};

extern const struct rule rules[];
extern const size_t nr_rules;

/* A kind of disk driver: the label prefix and the FreeBSD name. */
struct disk_kind {
	const char	*dk_prefix;	/* label of the driver: "PREFIX_N" */
	const char	*dk_name;	/* name of the disks: "vtbd" */
	int		dk_drives;	/* drives for each controller */
};

extern const struct disk_kind disk_kinds[];
extern const size_t nr_disk_kinds;

/* The owner of a node that no driver owns. */
#define OWNER_USER	(-1)	/* made by mknod(2) or symlink(2) */
#define OWNER_DIR	(-2)	/* a directory that devfs made for a path */
#define OWNER_FIXED	(-3)	/* a node that always exists */
/* The owner of a node from the device list of the driver of a major. */
#define OWNER_LIST(major)	(NR_DEVICES + (major))

/* node.c */
void node_add_fixed_dir(const char *name);
struct inode *node_add(const char *path, mode_t mode, uid_t uid, gid_t gid,
	dev_t dev, const char *link, int major);
void node_del_owner(int owner);
int node_rdlink(struct inode *node, char *ptr, size_t max, cbdata_t cbdata);
int node_slink(struct inode *parent, char *name, struct inode_stat *stat,
	char *path, cbdata_t cbdata);
int node_mknod(struct inode *parent, char *name, struct inode_stat *stat,
	cbdata_t cbdata);
int node_unlink(struct inode *node, cbdata_t cbdata);
int node_chstat(struct inode *node, struct inode_stat *stat, cbdata_t cbdata);
int node_lookup(struct inode *parent, char *name, cbdata_t cbdata);

/* list.c */
void list_sync(int major, const char *label);
void list_forget(int major);

/* disk.c */
void disk_probe(int major, const char *label);
void disk_lookup(const char *name);
void disk_forget(int major);

#endif
