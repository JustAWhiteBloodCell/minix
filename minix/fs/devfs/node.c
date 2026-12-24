/*
 * The nodes of devfs. Each node has a record (the cbdata of vtreefs) that
 * tells who made the node: a major (the node goes away when the driver of
 * the major stops), devfs itself, or a user (mknod, ln -s).
 */
#include "devfs.h"
#include <stdlib.h>
#include <string.h>

/* The descriptors that a process can have: below FD_TABLE_MAX of VFS. */
#define FDESC_MAX	65536

static int
is_dir(const struct inode *node)
{
	struct inode_stat istat;

	get_inode_stat(node, &istat);
	return S_ISDIR(istat.mode);
}

struct node_info {
	int	ni_owner;	/* a major, OWNER_LIST(major) or OWNER_* */
	char	*ni_link;	/* the target of a link, else NULL */
};

static struct node_info *
info_new(int owner, const char *link)
{
	struct node_info *ni;

	if ((ni = malloc(sizeof(*ni))) == NULL)
		return NULL;
	ni->ni_owner = owner;
	ni->ni_link = NULL;
	if (link != NULL && (ni->ni_link = strdup(link)) == NULL) {
		free(ni);
		return NULL;
	}
	return ni;
}

static void
info_free(struct node_info *ni)
{

	if (ni == NULL)
		return;
	free(ni->ni_link);
	free(ni);
}

/*
 * Add a node with the given details. If the node exists, do nothing.
 */
static struct inode *
add(struct inode *parent, const char *name, mode_t mode, uid_t uid,
	gid_t gid, dev_t dev, const char *link, int owner)
{
	struct inode_stat istat;
	struct node_info *ni;
	struct inode *node;

	if ((node = get_inode_by_name(parent, name)) != NULL)
		return node;

	if ((ni = info_new(owner, link)) == NULL)
		return NULL;

	memset(&istat, 0, sizeof(istat));
	istat.mode = mode;
	istat.uid = uid;
	istat.gid = gid;
	istat.size = (link != NULL) ? strlen(link) : 0;
	istat.dev = dev;

	if ((node = add_inode(parent, name, NO_INDEX, &istat, 0,
	    (cbdata_t)ni)) == NULL) {
		printf("devfs: no free inode for %s\n", name);
		info_free(ni);
	}
	return node;
}

/*
 * Add the directory of a path that the system uses as a mount point.
 */
void
node_add_fixed_dir(const char *name)
{

	(void)add(get_root_inode(), name, S_IFDIR | 0755, 0, 0, NO_DEV,
	    NULL, OWNER_FIXED);
}

/*
 * Add a node at a path below /dev, and the directories of the path.
 */
struct inode *
node_add(const char *path, mode_t mode, uid_t uid, gid_t gid, dev_t dev,
	const char *link, int major)
{
	char name[NAME_MAX + 1];
	struct inode *dir;
	const char *p, *slash;
	size_t len;

	dir = get_root_inode();
	for (p = path; (slash = strchr(p, '/')) != NULL; p = slash + 1) {
		len = slash - p;
		if (len == 0 || len > NAME_MAX)
			return NULL;
		memcpy(name, p, len);
		name[len] = '\0';
		if ((dir = add(dir, name, S_IFDIR | 0755, 0, 0, NO_DEV, NULL,
		    OWNER_DIR)) == NULL || !is_dir(dir))
			return NULL;
	}
	if (strlen(p) > NAME_MAX)
		return NULL;

	return add(dir, p, mode, uid, gid, dev, link, major);
}

/*
 * Delete a node and its record.
 */
static void
del(struct inode *node)
{

	info_free((struct node_info *)get_inode_cbdata(node));
	delete_inode(node);
}

/*
 * Delete the nodes of an owner below a directory. Delete a directory that
 * devfs made when it has no nodes after this.
 */
static void
del_owner(struct inode *dir, int owner)
{
	struct inode *node, *next;
	struct node_info *ni;

	for (node = get_first_inode(dir); node != NULL; node = next) {
		next = get_next_inode(node);
		ni = (struct node_info *)get_inode_cbdata(node);

		if (is_dir(node)) {
			del_owner(node, owner);
			if (ni->ni_owner == OWNER_DIR &&
			    get_first_inode(node) == NULL)
				del(node);
		} else if (ni->ni_owner == owner)
			del(node);
	}
}

void
node_del_owner(int owner)
{

	del_owner(get_root_inode(), owner);
}

/*
 * vtreefs hooks.
 */
int
node_rdlink(struct inode *node, char *ptr, size_t max, cbdata_t cbdata)
{
	struct node_info *ni = (struct node_info *)cbdata;

	if (ni == NULL || ni->ni_link == NULL)
		return EINVAL;
	if (strlcpy(ptr, ni->ni_link, max) >= max)
		return ENAMETOOLONG;
	return OK;
}

int
node_slink(struct inode *parent, char *name, struct inode_stat *stat,
	char *path, cbdata_t __unused cbdata)
{

	if (!is_dir(parent))
		return ENOTDIR;
	if (add(parent, name, stat->mode, stat->uid, stat->gid, NO_DEV, path,
	    OWNER_USER) == NULL)
		return ENOSPC;
	return OK;
}

int
node_mknod(struct inode *parent, char *name, struct inode_stat *stat,
	cbdata_t __unused cbdata)
{

	if (!is_dir(parent))
		return ENOTDIR;
	if (!S_ISCHR(stat->mode) && !S_ISBLK(stat->mode) &&
	    !S_ISDIR(stat->mode))
		return EINVAL;
	if (add(parent, name, stat->mode, stat->uid, stat->gid, stat->dev,
	    NULL, OWNER_USER) == NULL)
		return ENOSPC;
	return OK;
}

int
node_unlink(struct inode *node, cbdata_t __unused cbdata)
{

	if (is_dir(node))
		return EPERM;
	del(node);
	return OK;
}

int
node_chstat(struct inode *node, struct inode_stat *stat,
	cbdata_t __unused cbdata)
{

	set_inode_stat(node, stat);
	return OK;
}

/*
 * A lookup of a name that is not in the root directory probes a disk again
 * if the name starts with the name of a disk (disk.c). A lookup of
 * /dev/fd/N adds the node of descriptor N: VFS gives a duplicate of the
 * descriptor at the open of the node.
 */
int
node_lookup(struct inode *parent, char *name, cbdata_t __unused cbdata)
{
	char path[NAME_MAX + 4];
	unsigned long n;
	char *end;

	if (parent == get_root_inode()) {
		if (get_inode_by_name(parent, name) == NULL)
			disk_lookup(name);
		return OK;
	}
	if (get_parent_inode(parent) !=
	    get_root_inode() || strcmp(get_inode_name(parent), "fd"))
		return OK;

	if (name[0] < '0' || name[0] > '9' || (name[0] == '0' && name[1]))
		return OK;
	n = strtoul(name, &end, 10);
	if (*end != '\0' || n >= FDESC_MAX)
		return OK;

	snprintf(path, sizeof(path), "fd/%lu", n);
	(void)node_add(path, S_IFCHR | 0666, 0, 0, makedev(FDESC_MAJOR, n),
	    NULL, OWNER_FIXED);
	return OK;
}
