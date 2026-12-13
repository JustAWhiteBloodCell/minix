/* This file contains the main program of the VIRTIOFS file system server. */
/*
 * VIRTIOFS gives access to a directory of the host through a virtio-fs
 * device (for example QEMU vhost-user-fs-pci with virtiofsd):
 *
 *     +-------------+
 *     |  VIRTIOFS   |		virtiofs.c: options, start up
 *     +-------------+
 *            |
 *     +-------------+
 *     |   libsffs   |		Shared Folder File System library
 *     +-------------+
 *            |
 *     +-------------+
 *     | ops.c       |		libsffs operations as FUSE requests
 *     | node.c      |		path to FUSE node ID cache
 *     | vq.c        |		FUSE requests on the virtqueues
 *     +-------------+
 *            |
 *     +-------------+
 *     |  libvirtio  |		virtio 1.0 PCI transport
 *     +-------------+
 *  ========  |  ========		(system boundary)
 *     +-------------+
 *     |  virtiofsd  |		on the host
 *     +-------------+
 *
 * Usage: mount -t virtiofs -o tag=<tag>[,uid=..,gid=..,fmask=..,dmask=..]
 *        none <directory>
 */

#include "inc.h"

#include <minix/optset.h>

static char tag[64];
static struct sffs_params params;

static struct optset optset_table[] = {
	{ "tag",    OPT_STRING, tag,                 sizeof(tag)             },
	{ "prefix", OPT_STRING, params.p_prefix,     sizeof(params.p_prefix) },
	{ "uid",    OPT_INT,    &params.p_uid,       10                      },
	{ "gid",    OPT_INT,    &params.p_gid,       10                      },
	{ "fmask",  OPT_INT,    &params.p_file_mask, 8                       },
	{ "dmask",  OPT_INT,    &params.p_dir_mask,  8                       },
	{ NULL,     0,          NULL,                0                       }
};

/*
 * Initialize this file server. Called at startup time.
 */
static int
init(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
	int i, r;

	/* Set defaults. */
	strlcpy(tag, "host", sizeof(tag));
	params.p_prefix[0] = 0;
	params.p_uid = 0;
	params.p_gid = 0;
	params.p_file_mask = 0755;
	params.p_dir_mask = 0755;
	params.p_case_insens = FALSE;

	for (i = 1; i < env_argc - 1; i++)
		if (!strcmp(env_argv[i], "-o"))
			optset_parse(optset_table, env_argv[++i]);

	node_init();

	if ((r = vq_init(tag)) != OK)
		return r;

	if ((r = sffs_init("VIRTIOFS", &virtiofs_table, &params)) != OK) {
		vq_cleanup();
		return r;
	}

	return OK;
}

/*
 * Local SEF initialization.
 */
static void
sef_local_startup(void)
{
	sef_setcb_init_fresh(init);
	sef_setcb_signal_handler(sffs_signal);

	sef_startup();
}

int
main(int argc, char **argv)
{
	env_setargs(argc, argv);
	sef_local_startup();

	sffs_loop();

	node_cleanup();
	vq_cleanup();

	return EXIT_SUCCESS;
}
