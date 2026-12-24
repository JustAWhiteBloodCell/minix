/* SHMFS - a file system of memory objects (/dev/shm).
 *
 * Each regular file is a memory object of VM. The object is bound to the
 * file, so mmap(2) of the file maps the pages of the object directly, also
 * as a writable shared mapping. read(2) and write(2) map a part of the
 * object into this server and copy the data.
 *
 * shm_open(3) and memfd_create(2) of libc use this file system. The file
 * system has one directory, the root, and only regular files.
 */

#include <minix/drivers.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <machine/vmparam.h>
#include <sys/dirent.h>
#include <sys/statvfs.h>
#include <assert.h>

#define ROOT_INO_NR	1	/* inode number of the root directory */
#define BASE_INO_NR	2	/* inode number of the first file */
#define NR_NODES	4096	/* files in the file system */
#define GETDENTS_BUF	1024	/* size of the buffer for getdents */
#define MAX_FILE_SIZE	(1024L * 1024 * 1024)	/* limit of VM */

struct node {
	int		in_use;
	char		name[NAME_MAX + 1];	/* empty: unlinked */
	int		refs;		/* references from VFS */
	int		obj;		/* identifier of the memory object */
	off_t		size;
	mode_t		mode;
	uid_t		uid;
	gid_t		gid;
	struct timespec	atime, mtime, ctime;
};

static struct node nodes[NR_NODES];
static mode_t root_mode = S_IFDIR | 01777;
static dev_t shm_dev = NO_DEV;

static struct node *get_node(ino_t ino_nr)
{
	struct node *n;

	if(ino_nr < BASE_INO_NR || ino_nr >= BASE_INO_NR + NR_NODES)
		return NULL;
	n = &nodes[ino_nr - BASE_INO_NR];
	return n->in_use ? n : NULL;
}

static ino_t node_ino(struct node *n)
{
	return BASE_INO_NR + (n - nodes);
}

static struct node *find_name(const char *name)
{
	struct node *n;

	for(n = &nodes[0]; n < &nodes[NR_NODES]; n++)
		if(n->in_use && n->name[0] != '\0' && !strcmp(n->name, name))
			return n;
	return NULL;
}

static void now(struct timespec *ts)
{
	(void) clock_time(ts);
}

static void fill_node(struct node *n, struct fsdriver_node *fn)
{
	fn->fn_ino_nr = node_ino(n);
	fn->fn_mode = n->mode;
	fn->fn_uid = n->uid;
	fn->fn_gid = n->gid;
	fn->fn_size = n->size;
	fn->fn_dev = NO_DEV;
}

/* Free a node that has no name and no references from VFS. Processes that
 * map the object keep the pages until they unmap them.
 */
static void check_free(struct node *n)
{
	if(n->refs > 0 || n->name[0] != '\0')
		return;
	if(vm_memobj_unbind(n->obj) != OK || vm_memobj_release(n->obj) != OK)
		printf("SHMFS: cannot release object %d\n", n->obj);
	memset(n, 0, sizeof(*n));
}

static int shmfs_mount(dev_t dev, unsigned int flags,
	struct fsdriver_node *root_node, unsigned int *res_flags)
{
	if(flags & REQ_ISROOT)
		return EINVAL;
	shm_dev = dev;

	root_node->fn_ino_nr = ROOT_INO_NR;
	root_node->fn_mode = root_mode;
	root_node->fn_uid = 0;
	root_node->fn_gid = 0;
	root_node->fn_size = 0;
	root_node->fn_dev = NO_DEV;
	*res_flags = RES_NOFLAGS;
	return OK;
}

static void shmfs_unmount(void)
{
	struct node *n;

	for(n = &nodes[0]; n < &nodes[NR_NODES]; n++) {
		if(!n->in_use)
			continue;
		n->refs = 0;
		n->name[0] = '\0';
		check_free(n);
	}
}

static int shmfs_lookup(ino_t dir_nr, char *name, struct fsdriver_node *node,
	int *is_mountpt)
{
	struct node *n;

	if(dir_nr != ROOT_INO_NR)
		return ENOTDIR;
	*is_mountpt = FALSE;

	if(!strcmp(name, ".") || !strcmp(name, "..")) {
		node->fn_ino_nr = ROOT_INO_NR;
		node->fn_mode = root_mode;
		node->fn_uid = 0;
		node->fn_gid = 0;
		node->fn_size = 0;
		node->fn_dev = NO_DEV;
		return OK;
	}

	if((n = find_name(name)) == NULL)
		return ENOENT;
	n->refs++;
	fill_node(n, node);
	return OK;
}

static int shmfs_create(ino_t dir_nr, char *name, mode_t mode, uid_t uid,
	gid_t gid, struct fsdriver_node *node)
{
	struct node *n;
	int r;

	if(dir_nr != ROOT_INO_NR)
		return ENOTDIR;
	if(!S_ISREG(mode))
		return EPERM;
	if(strlen(name) > NAME_MAX)
		return ENAMETOOLONG;
	if(find_name(name) != NULL)
		return EEXIST;

	for(n = &nodes[0]; n < &nodes[NR_NODES]; n++)
		if(!n->in_use)
			break;
	if(n >= &nodes[NR_NODES])
		return ENOSPC;

	memset(n, 0, sizeof(*n));
	if((r = vm_memobj_create(0, 0, &n->obj)) != OK)
		return r;
	if((r = vm_memobj_bind(n->obj, shm_dev, node_ino(n))) != OK) {
		vm_memobj_release(n->obj);
		return r;
	}
	n->in_use = TRUE;
	strlcpy(n->name, name, sizeof(n->name));
	n->refs = 1;
	n->mode = mode;
	n->uid = uid;
	n->gid = gid;
	now(&n->mtime);
	n->atime = n->ctime = n->mtime;

	fill_node(n, node);
	return OK;
}

static int shmfs_putnode(ino_t ino_nr, unsigned int count)
{
	struct node *n;

	if(ino_nr == ROOT_INO_NR)
		return OK;
	if((n = get_node(ino_nr)) == NULL || count > (unsigned int) n->refs)
		return EINVAL;
	n->refs -= count;
	check_free(n);
	return OK;
}

static int set_size(struct node *n, off_t size)
{
	int r;

	if(size < 0 || size > MAX_FILE_SIZE)
		return EFBIG;
	if((r = vm_memobj_resize(n->obj, (size_t) size)) != OK)
		return r;
	n->size = size;
	now(&n->mtime);
	n->ctime = n->mtime;
	return OK;
}

/* Map the pages of 'n' that hold bytes 'pos' to 'pos' + 'len' into this
 * server. Return the address of byte 'pos'.
 */
static int map_range(struct node *n, off_t pos, size_t len, char **ptr,
	void **base, size_t *maplen)
{
	off_t start;
	int r;

	start = pos - (pos % PAGE_SIZE);
	*maplen = roundup(pos + len, PAGE_SIZE) - start;
	if((r = vm_memobj_map(n->obj, sef_self(), NULL, *maplen, start,
	    PROT_READ | PROT_WRITE, MAP_SHARED, base)) != OK)
		return r;
	*ptr = (char *) *base + (pos - start);
	return OK;
}

static ssize_t shmfs_read(ino_t ino_nr, struct fsdriver_data *data,
	size_t bytes, off_t pos, int call)
{
	struct node *n;
	void *base;
	size_t maplen;
	char *ptr;
	int r;

	if((n = get_node(ino_nr)) == NULL)
		return EINVAL;
	if(pos >= n->size)
		return 0;
	if(bytes > (size_t) (n->size - pos))
		bytes = n->size - pos;
	if(bytes == 0)
		return 0;

	if((r = map_range(n, pos, bytes, &ptr, &base, &maplen)) != OK)
		return r;
	r = fsdriver_copyout(data, 0, ptr, bytes);
	munmap(base, maplen);
	if(r != OK)
		return r;
	now(&n->atime);
	return bytes;
}

static ssize_t shmfs_write(ino_t ino_nr, struct fsdriver_data *data,
	size_t bytes, off_t pos, int call)
{
	struct node *n;
	void *base;
	size_t maplen;
	char *ptr;
	int r;

	if((n = get_node(ino_nr)) == NULL)
		return EINVAL;
	if(bytes == 0)
		return 0;
	if(pos < 0 || pos > MAX_FILE_SIZE || bytes > MAX_FILE_SIZE - pos)
		return EFBIG;
	if(pos + (off_t) bytes > n->size &&
	    (r = set_size(n, pos + bytes)) != OK)
		return r;

	if((r = map_range(n, pos, bytes, &ptr, &base, &maplen)) != OK)
		return r;
	r = fsdriver_copyin(data, 0, ptr, bytes);
	munmap(base, maplen);
	if(r != OK)
		return r;
	now(&n->mtime);
	n->ctime = n->mtime;
	return bytes;
}

static int shmfs_trunc(ino_t ino_nr, off_t start_pos, off_t end_pos)
{
	struct node *n;
	void *base;
	size_t maplen;
	char *ptr;
	int r;

	if((n = get_node(ino_nr)) == NULL)
		return EINVAL;

	/* An end of 0 sets the size of the file. */
	if(end_pos == 0)
		return set_size(n, start_pos);

	/* Otherwise, clear the bytes from start_pos to end_pos. */
	if(end_pos > n->size)
		end_pos = n->size;
	if(start_pos >= end_pos)
		return OK;
	if((r = map_range(n, start_pos, end_pos - start_pos, &ptr, &base,
	    &maplen)) != OK)
		return r;
	memset(ptr, 0, end_pos - start_pos);
	munmap(base, maplen);
	now(&n->mtime);
	n->ctime = n->mtime;
	return OK;
}

static ssize_t shmfs_getdents(ino_t ino_nr, struct fsdriver_data *data,
	size_t bytes, off_t *posp)
{
	struct fsdriver_dentry fsdentry;
	static char buf[GETDENTS_BUF];
	const char *name;
	unsigned int type;
	struct node *n;
	off_t pos;
	ssize_t r;

	if(ino_nr != ROOT_INO_NR)
		return ENOTDIR;

	fsdriver_dentry_init(&fsdentry, data, bytes, buf, sizeof(buf));

	for(;;) {
		pos = (*posp)++;
		if(pos < 2) {
			name = (pos == 0) ? "." : "..";
			ino_nr = ROOT_INO_NR;
			type = DT_DIR;
		} else {
			if(pos - 2 >= NR_NODES)
				break;
			n = &nodes[pos - 2];
			if(!n->in_use || n->name[0] == '\0')
				continue;
			name = n->name;
			ino_nr = node_ino(n);
			type = DT_REG;
		}

		if((r = fsdriver_dentry_add(&fsdentry, ino_nr, name,
		    strlen(name), type)) < 0)
			return r;
		if(r == 0) {
			(*posp)--;	/* the buffer is full */
			break;
		}
	}

	return fsdriver_dentry_finish(&fsdentry);
}

static int shmfs_unlink(ino_t dir_nr, char *name, int call)
{
	struct node *n;

	if(dir_nr != ROOT_INO_NR)
		return ENOTDIR;
	if(call == FSC_RMDIR)
		return ENOTDIR;
	if((n = find_name(name)) == NULL)
		return ENOENT;
	n->name[0] = '\0';
	now(&n->ctime);
	check_free(n);
	return OK;
}

static int shmfs_rename(ino_t old_dir_nr, char *old_name, ino_t new_dir_nr,
	char *new_name)
{
	struct node *n, *old;

	if(old_dir_nr != ROOT_INO_NR || new_dir_nr != ROOT_INO_NR)
		return ENOTDIR;
	if((n = find_name(old_name)) == NULL)
		return ENOENT;
	if(strlen(new_name) > NAME_MAX)
		return ENAMETOOLONG;
	if((old = find_name(new_name)) != NULL && old != n) {
		old->name[0] = '\0';
		check_free(old);
	}
	strlcpy(n->name, new_name, sizeof(n->name));
	now(&n->ctime);
	return OK;
}

static int shmfs_stat(ino_t ino_nr, struct stat *st)
{
	struct node *n;

	if(ino_nr == ROOT_INO_NR) {
		st->st_mode = root_mode;
		st->st_nlink = 2;
		return OK;
	}
	if((n = get_node(ino_nr)) == NULL)
		return EINVAL;
	st->st_mode = n->mode;
	st->st_nlink = (n->name[0] != '\0') ? 1 : 0;
	st->st_uid = n->uid;
	st->st_gid = n->gid;
	st->st_size = n->size;
	st->st_blksize = PAGE_SIZE;
	st->st_blocks = roundup(n->size, PAGE_SIZE) / 512;
	st->st_atimespec = n->atime;
	st->st_mtimespec = n->mtime;
	st->st_ctimespec = n->ctime;
	return OK;
}

static int shmfs_chown(ino_t ino_nr, uid_t uid, gid_t gid, mode_t *mode)
{
	struct node *n;

	if((n = get_node(ino_nr)) == NULL)
		return EPERM;
	n->uid = uid;
	n->gid = gid;
	n->mode &= ~(S_ISUID | S_ISGID);
	*mode = n->mode;
	now(&n->ctime);
	return OK;
}

static int shmfs_chmod(ino_t ino_nr, mode_t *mode)
{
	struct node *n;

	if((n = get_node(ino_nr)) == NULL)
		return EPERM;
	n->mode = (n->mode & S_IFMT) | (*mode & ALLPERMS);
	*mode = n->mode;
	now(&n->ctime);
	return OK;
}

static int shmfs_utime(ino_t ino_nr, struct timespec *atime,
	struct timespec *mtime)
{
	struct node *n;

	if((n = get_node(ino_nr)) == NULL)
		return EPERM;
	n->atime = *atime;
	n->mtime = *mtime;
	now(&n->ctime);
	return OK;
}

static int shmfs_statvfs(struct statvfs *st)
{
	struct node *n;
	unsigned long used = 0;

	for(n = &nodes[0]; n < &nodes[NR_NODES]; n++)
		if(n->in_use)
			used++;
	st->f_bsize = PAGE_SIZE;
	st->f_frsize = PAGE_SIZE;
	st->f_files = NR_NODES;
	st->f_ffree = NR_NODES - used;
	st->f_favail = st->f_ffree;
	st->f_namemax = NAME_MAX;
	return OK;
}

static int shmfs_init(int __unused type, sef_init_info_t * __unused info)
{
	return OK;
}

static void shmfs_signal(int sig)
{
	if(sig == SIGTERM)
		fsdriver_terminate();
}

static struct fsdriver shmfs_table = {
	.fdr_mount	= shmfs_mount,
	.fdr_unmount	= shmfs_unmount,
	.fdr_lookup	= shmfs_lookup,
	.fdr_create	= shmfs_create,
	.fdr_putnode	= shmfs_putnode,
	.fdr_read	= shmfs_read,
	.fdr_write	= shmfs_write,
	.fdr_trunc	= shmfs_trunc,
	.fdr_getdents	= shmfs_getdents,
	.fdr_unlink	= shmfs_unlink,
	.fdr_rmdir	= shmfs_unlink,
	.fdr_rename	= shmfs_rename,
	.fdr_stat	= shmfs_stat,
	.fdr_chown	= shmfs_chown,
	.fdr_chmod	= shmfs_chmod,
	.fdr_utime	= shmfs_utime,
	.fdr_statvfs	= shmfs_statvfs,
};

int main(void)
{
	sef_setcb_init_fresh(shmfs_init);
	sef_setcb_signal_handler(shmfs_signal);
	sef_startup();

	fsdriver_task(&shmfs_table);
	return 0;
}
