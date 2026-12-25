/* VTreeFS - stadir.c - file and file system status management */

#include "inc.h"

/*
 * Return the number of links to a node. A directory has a link from its
 * parent, its "." entry, and the ".." entry of each directory in it.
 */
static nlink_t
link_count(const struct inode * node)
{
	const struct inode *child;
	nlink_t count;

	if (is_inode_deleted(node))
		return 0;
	if (!S_ISDIR(node->i_stat.mode))
		return 1;

	count = 2;
	for (child = get_first_inode(node); child != NULL;
	    child = get_next_inode(child))
		if (S_ISDIR(child->i_stat.mode))
			count++;
	return count;
}

/*
 * Retrieve file status.
 */
int
fs_stat(ino_t ino_nr, struct stat * buf)
{
	char path[PATH_MAX];
	time_t cur_time;
	struct inode *node;
	int r;

	if ((node = find_inode(ino_nr)) == NULL)
		return EINVAL;

	/* Fill in the basic info. */
	buf->st_mode = node->i_stat.mode;
	buf->st_nlink = link_count(node);
	buf->st_uid = node->i_stat.uid;
	buf->st_gid = node->i_stat.gid;
	buf->st_rdev = (dev_t) node->i_stat.dev;
	buf->st_size = node->i_stat.size;

	/*
	 * stdio takes the size of its buffer from st_blksize, and gives large
	 * writes to write(2) in parts of that size: use the page size, as
	 * other systems do for devices.
	 */
	buf->st_blksize = PAGE_SIZE;

	/* If it is a symbolic link, return the size of the link target. */
	if (S_ISLNK(node->i_stat.mode) && vtreefs_hooks->rdlink_hook != NULL) {
		r = vtreefs_hooks->rdlink_hook(node, path, sizeof(path),
		    get_inode_cbdata(node));

		if (r == OK)
			buf->st_size = strlen(path);
	}

	/* Take the current time as file time for all files. */
	cur_time = clock_time(NULL);
	buf->st_atime = cur_time;
	buf->st_mtime = cur_time;
	buf->st_ctime = cur_time;

	return OK;
}

/*
 * Change file mode.
 */
int
fs_chmod(ino_t ino_nr, mode_t * mode)
{
	struct inode *node;
	struct inode_stat istat;
	int r;

	if ((node = find_inode(ino_nr)) == NULL)
		return EINVAL;

	if (vtreefs_hooks->chstat_hook == NULL)
		return ENOSYS;

	get_inode_stat(node, &istat);

	istat.mode = (istat.mode & ~ALL_MODES) | (*mode & ALL_MODES);

	r = vtreefs_hooks->chstat_hook(node, &istat, get_inode_cbdata(node));

	if (r != OK)
		return r;

	get_inode_stat(node, &istat);

	*mode = istat.mode;

	return OK;
}

/*
 * Change file ownership.
 */
int
fs_chown(ino_t ino_nr, uid_t uid, gid_t gid, mode_t * mode)
{
	struct inode *node;
	struct inode_stat istat;
	int r;

	if ((node = find_inode(ino_nr)) == NULL)
		return EINVAL;

	if (vtreefs_hooks->chstat_hook == NULL)
		return ENOSYS;

	get_inode_stat(node, &istat);

	istat.uid = uid;
	istat.gid = gid;
	istat.mode &= ~(S_ISUID | S_ISGID);

	r = vtreefs_hooks->chstat_hook(node, &istat, get_inode_cbdata(node));

	if (r != OK)
		return r;

	get_inode_stat(node, &istat);

	*mode = istat.mode;

	return OK;
}

/*
 * Retrieve file system statistics.
 */
int
fs_statvfs(struct statvfs * buf)
{

	buf->f_flag = ST_NOTRUNC;
	buf->f_namemax = NAME_MAX;

	return OK;
}
