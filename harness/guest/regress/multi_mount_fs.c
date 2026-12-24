/*
 * The file server of multi_mount.sh: one server with several mounts, as ZFS
 * needs it. Each mount is a file system in memory. All of them have the same
 * inode numbers: 1 is the root, 2 is the directory "dir", and the files come
 * after them. The name of the source tells which file system to mount; a second
 * mount of the same one gives EBUSY.
 *
 * statvfs(2) gives in f_files the checksum of the source, and in f_ffree the
 * number of sync requests that the mount got.
 *
 * The name "end" in a lookup and the source "end" in a mount make the server
 * end: it waits for 1 second and exits. In the meantime VFS waits for the
 * reply, and other requests to the server wait in the kernel.
 *
 * With the argument "threads", threads do the requests.
 */
#include <minix/drivers.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <sys/dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <string.h>

#define ROOT_INO	1
#define DIR_INO		2
#define FILE_INO	3	/* the first file */
#define NR_FILES	8
#define FILE_SIZE	8192

struct file {
	char name[32];		/* "": no name */
	int refs;		/* the references of VFS */
	int used;
	off_t size;
	char data[FILE_SIZE];
};

static struct fs {
	char source[64];	/* "": no mount */
	int syncs;
	int dir_is_mountpt;	/* until the last reference goes */
	int dir_refs;
	struct file files[NR_FILES];
} *mounts[FS_MAX_MOUNTS + 1];

static void
end_server(void)
{

	(void)tickdelay(sys_hz());
	exit(1);
}

static struct fs *
fs_of(ino_t ino)
{
	unsigned int mnt = FS_INO_MOUNT(ino);

	if (mnt < 1 || mnt > FS_MAX_MOUNTS || mounts[mnt] == NULL)
		panic("a request for mount %u", mnt);
	return mounts[mnt];
}

static struct file *
file_of(ino_t ino)
{
	ino_t nr = FS_INO_NR(ino);

	if (nr < FILE_INO || nr >= FILE_INO + NR_FILES)
		return NULL;
	return &fs_of(ino)->files[nr - FILE_INO];
}

static void
make_node(ino_t ino, struct fsdriver_node *node)
{
	struct file *f = file_of(ino);

	memset(node, 0, sizeof(*node));
	node->fn_ino_nr = ino;
	node->fn_mode = f != NULL ? S_IFREG | 0644 : S_IFDIR | 0755;
	node->fn_size = f != NULL ? f->size : 0;
	node->fn_dev = NO_DEV;
}

static int
find_file(struct fs *fs, const char *name)
{
	int i;

	for (i = 0; i < NR_FILES; i++)
		if (fs->files[i].used && strcmp(fs->files[i].name, name) == 0)
			return i;
	return -1;
}

static int
fs_mount(unsigned int mnt, const char *source, dev_t dev, unsigned int flags,
    struct fsdriver_node *root, unsigned int *res_flags)
{
	unsigned int i;

	for (i = 1; i <= FS_MAX_MOUNTS; i++)
		if (mounts[i] != NULL && strcmp(mounts[i]->source, source) == 0)
			return EBUSY;
	if (strcmp(source, "refuse") == 0)
		return ENXIO;
	if (strcmp(source, "end") == 0)
		end_server();
	if (mounts[mnt] != NULL)
		panic("mount %u is in use", mnt);
	if ((mounts[mnt] = calloc(1, sizeof(struct fs))) == NULL)
		return ENOMEM;
	strlcpy(mounts[mnt]->source, source, sizeof(mounts[mnt]->source));
	make_node(FS_INO(mnt, ROOT_INO), root);
	*res_flags |= RES_64BIT;
	return OK;
}

static void
fs_unmount(unsigned int mnt)
{
	int i;

	for (i = 0; i < NR_FILES; i++)
		if (mounts[mnt]->files[i].refs != 0)
			printf("multi_mount_fs: %s: file %d has %d references\n",
			    mounts[mnt]->source, i, mounts[mnt]->files[i].refs);
	free(mounts[mnt]);
	mounts[mnt] = NULL;
}

static int
fs_lookup(ino_t dir, char *name, struct fsdriver_node *node, int *is_mountpt)
{
	struct fs *fs = fs_of(dir);
	unsigned int mnt = FS_INO_MOUNT(dir);
	ino_t nr = FS_INO_NR(dir);
	int i;

	*is_mountpt = FALSE;
	if (strcmp(name, "end") == 0)
		end_server();
	if (strcmp(name, ".") == 0)
		;
	else if (strcmp(name, "..") == 0)
		nr = ROOT_INO;
	else if (nr != ROOT_INO)
		return ENOENT;
	else if (strcmp(name, "dir") == 0)
		nr = DIR_INO;
	else if ((i = find_file(fs, name)) >= 0)
		nr = FILE_INO + i;
	else
		return ENOENT;
	if (nr == DIR_INO) {
		*is_mountpt = fs->dir_is_mountpt;
		__sync_add_and_fetch(&fs->dir_refs, 1);
	}
	if (nr >= FILE_INO)
		__sync_add_and_fetch(&fs->files[nr - FILE_INO].refs, 1);
	make_node(FS_INO(mnt, nr), node);
	return OK;
}

static int
fs_putnode(ino_t ino, unsigned int count)
{
	struct file *f = file_of(ino);

	if (FS_INO_NR(ino) == DIR_INO &&
	    __sync_sub_and_fetch(&fs_of(ino)->dir_refs, count) == 0)
		fs_of(ino)->dir_is_mountpt = FALSE;
	if (f == NULL)
		return OK;
	if (__sync_sub_and_fetch(&f->refs, count) == 0 && f->name[0] == '\0')
		f->used = FALSE;
	return OK;
}

static int
fs_mountpt(ino_t ino)
{

	if (FS_INO_NR(ino) != DIR_INO || fs_of(ino)->dir_is_mountpt)
		return EBUSY;
	fs_of(ino)->dir_is_mountpt = TRUE;
	return OK;
}

static ssize_t
fs_read(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t pos,
    int call)
{
	struct file *f = file_of(ino);
	int r;

	if (f == NULL)
		return EISDIR;
	if (pos >= f->size)
		return 0;
	if (bytes > f->size - pos)
		bytes = f->size - pos;
	r = fsdriver_copyout(data, 0, f->data + pos, bytes);
	return r == OK ? (ssize_t)bytes : r;
}

static ssize_t
fs_write(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t pos,
    int call)
{
	struct file *f = file_of(ino);
	int r;

	if (pos >= FILE_SIZE || bytes > FILE_SIZE - pos)
		return EFBIG;
	if ((r = fsdriver_copyin(data, 0, f->data + pos, bytes)) != OK)
		return r;
	if (f->size < pos + (off_t)bytes)
		f->size = pos + bytes;
	return bytes;
}

static int
fs_trunc(ino_t ino, off_t start, off_t end)
{

	file_of(ino)->size = start;
	return OK;
}

static ssize_t
fs_getdents(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t *pos)
{
	struct fsdriver_dentry d;
	struct fs *fs = fs_of(ino);
	char buf[1024];
	const char *name;
	ino_t nr;
	ssize_t r;

	fsdriver_dentry_init(&d, data, bytes, buf, sizeof(buf));
	for (; *pos < 3 + NR_FILES; (*pos)++) {
		nr = ROOT_INO;
		if (*pos == 0) {
			name = ".";
			nr = FS_INO_NR(ino);
		} else if (*pos == 1)
			name = "..";
		else if (FS_INO_NR(ino) != ROOT_INO)
			continue;
		else if (*pos == 2) {
			name = "dir";
			nr = DIR_INO;
		} else {
			if (fs->files[*pos - 3].name[0] == '\0')
				continue;
			name = fs->files[*pos - 3].name;
			nr = FILE_INO + *pos - 3;
		}
		r = fsdriver_dentry_add(&d, nr, name, strlen(name),
		    nr >= FILE_INO ? DT_REG : DT_DIR);
		if (r < 0)
			return r;
		if (r == 0)
			break;
	}
	return fsdriver_dentry_finish(&d);
}

static int
fs_create(ino_t dir, char *name, mode_t mode, uid_t uid, gid_t gid,
    struct fsdriver_node *node)
{
	struct fs *fs = fs_of(dir);
	int i;

	if (find_file(fs, name) >= 0)
		return EEXIST;
	for (i = 0; i < NR_FILES; i++)
		if (!fs->files[i].used)
			break;
	if (i == NR_FILES)
		return ENOSPC;
	memset(&fs->files[i], 0, sizeof(fs->files[i]));
	fs->files[i].used = TRUE;
	fs->files[i].refs = 1;
	strlcpy(fs->files[i].name, name, sizeof(fs->files[i].name));
	make_node(FS_INO(FS_INO_MOUNT(dir), FILE_INO + i), node);
	return OK;
}

static int
fs_unlink(ino_t dir, char *name, int call)
{
	struct fs *fs = fs_of(dir);
	int i;

	if ((i = find_file(fs, name)) < 0)
		return ENOENT;
	fs->files[i].name[0] = '\0';
	if (fs->files[i].refs == 0)
		fs->files[i].used = FALSE;
	return OK;
}

static int
fs_rename(ino_t old_dir, char *old_name, ino_t new_dir, char *new_name)
{
	struct fs *fs = fs_of(old_dir);
	int i;

	if (fs != fs_of(new_dir))
		panic("a rename between two mounts");
	if ((i = find_file(fs, old_name)) < 0)
		return ENOENT;
	if (find_file(fs, new_name) >= 0)
		(void)fs_unlink(new_dir, new_name, 0);
	strlcpy(fs->files[i].name, new_name, sizeof(fs->files[i].name));
	return OK;
}

static int
fs_stat(ino_t ino, struct stat *st)
{
	struct file *f = file_of(ino);

	st->st_mode = f != NULL ? S_IFREG | 0644 : S_IFDIR | 0755;
	st->st_nlink = f != NULL ? f->name[0] != '\0' : 2;
	st->st_size = f != NULL ? f->size : 0;
	return OK;
}

static int
fs_statvfs(unsigned int mnt, struct statvfs *st)
{
	const char *s;

	st->f_bsize = st->f_frsize = st->f_iosize = 512;
	st->f_namemax = 31;
	for (s = mounts[mnt]->source; *s != '\0'; s++)
		st->f_files = st->f_files * 31 % 1000003 + (unsigned char)*s;
	st->f_ffree = mounts[mnt]->syncs;
	return OK;
}

static void
fs_sync(unsigned int mnt)
{

	__sync_add_and_fetch(&mounts[mnt]->syncs, 1);
}

static struct fsdriver table = {
	.fdr_mmount	= fs_mount,
	.fdr_munmount	= fs_unmount,
	.fdr_mstatvfs	= fs_statvfs,
	.fdr_msync	= fs_sync,
	.fdr_lookup	= fs_lookup,
	.fdr_putnode	= fs_putnode,
	.fdr_mountpt	= fs_mountpt,
	.fdr_read	= fs_read,
	.fdr_write	= fs_write,
	.fdr_trunc	= fs_trunc,
	.fdr_getdents	= fs_getdents,
	.fdr_create	= fs_create,
	.fdr_unlink	= fs_unlink,
	.fdr_rename	= fs_rename,
	.fdr_stat	= fs_stat,
};

static void
on_signal(int signo)
{

	if (signo == SIGTERM)
		fsdriver_terminate();
}

int
main(int argc, char *argv[])
{

	env_setargs(argc, argv);
	sef_setcb_signal_handler(on_signal);
	sef_startup();
	if (argc > 1 && strcmp(argv[argc - 1], "threads") == 0)
		fsdriver_task_threads(&table, 4);
	else
		fsdriver_task(&table);
	return 0;
}
