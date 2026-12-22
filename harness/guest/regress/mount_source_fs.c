/*
 * The file server of mount_source.sh. Its file system has one directory, the
 * root. The size of the root is a checksum of the source of the mount, thus
 * stat(2) tells which name the server got. The source "refuse" gives ENXIO.
 */
#include <minix/drivers.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <string.h>

#define ROOT_INO	1

static off_t root_size;

static void
root_node(struct fsdriver_node *node)
{

	memset(node, 0, sizeof(*node));
	node->fn_ino_nr = ROOT_INO;
	node->fn_mode = S_IFDIR | 0755;
	node->fn_size = root_size;
	node->fn_dev = NO_DEV;
}

static int
fs_mount_source(const char *source, dev_t dev, unsigned int flags,
    struct fsdriver_node *root, unsigned int *res_flags)
{

	if (strcmp(source, "refuse") == 0)
		return ENXIO;
	root_size = 0;
	while (*source != '\0')
		root_size = root_size * 31 % 1000003 + (unsigned char)*source++;
	root_node(root);
	return OK;
}

static int
fs_lookup(ino_t dir, char *name, struct fsdriver_node *node, int *is_mountpt)
{

	/* libfsdriver looks up "." for the directory of a request. */
	if (strcmp(name, ".") != 0)
		return ENOENT;
	root_node(node);
	*is_mountpt = FALSE;
	return OK;
}

static int
fs_putnode(ino_t ino, unsigned int count)
{

	return OK;
}

static int
fs_stat(ino_t ino, struct stat *st)
{

	st->st_mode = S_IFDIR | 0755;
	st->st_nlink = 2;
	st->st_size = root_size;
	return OK;
}

static int
fs_statvfs(struct statvfs *st)
{

	st->f_bsize = st->f_frsize = st->f_iosize = 512;
	st->f_namemax = NAME_MAX;
	return OK;
}

static struct fsdriver table = {
	.fdr_mount_source	= fs_mount_source,
	.fdr_lookup		= fs_lookup,
	.fdr_putnode		= fs_putnode,
	.fdr_stat		= fs_stat,
	.fdr_statvfs		= fs_statvfs,
};

static void
on_signal(int signo)
{

	if (signo == SIGTERM)
		fsdriver_terminate();
}

int
main(void)
{

	sef_setcb_signal_handler(on_signal);
	sef_startup();
	fsdriver_task(&table);
	return 0;
}
