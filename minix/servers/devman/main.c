#define _SYSTEM		1	/* tell headers that this is the kernel */

#include <minix/config.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <lib.h>
#include <minix/timers.h>

#include <minix/callnr.h>
#include <minix/type.h>
#include <minix/const.h>
#include <minix/com.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <minix/vfsif.h>
#include <minix/endpoint.h>
#include <minix/sysinfo.h>
#include <minix/u64.h>
#include <minix/sysinfo.h>
#include <minix/type.h>
#include <minix/ipc.h>

#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/stat.h>


#include <minix/vtreefs.h>
#include <minix/chardriver.h>
#include "devman.h"
#include "proto.h"

static void init_hook(void) {
	static int first = 1;
	
	if (first) {
		devman_init_devices();
		/* Tell VFS that the driver of /dev/devctl runs. */
		chardriver_announce();
		/* Tell the bus drivers that they can add devices. */
		if (ds_publish_u32(DEVMAN_TREE_KEY, 1, DSF_OVERWRITE) != OK)
			printf("devman: cannot publish %s\n", DEVMAN_TREE_KEY);
		first = 0;
	}
}


static void message_hook(message *m, int ipc_status)
{
	if (IS_CDEV_RQ(m->m_type)) {
		chardriver_process(&devctl_tab, m, ipc_status);
		return;
	}

	switch (m->m_type) {
	case DEVMAN_ADD_DEV:
		do_add_device(m);
		break;
	case DEVMAN_DEL_DEV:
		do_del_device(m);
		break;
	case DEVMAN_BIND:
		do_bind_device(m);
		break;
	case DEVMAN_UNBIND:
		do_unbind_device(m);
		break;
	case DEVMAN_SET_DRIVER:
		do_set_driver(m);
		break;
	}
}

static ssize_t
read_hook
(struct inode *inode, char *ptr, size_t len, off_t offset, cbdata_t cbdata)
{
	struct devman_inode *d_inode = (struct devman_inode *) cbdata;

	return d_inode->read_fn(ptr, len, offset, d_inode->data);
}


int main (int argc, char* argv[])
{

	static struct fs_hooks hooks;
	static struct inode_stat root_stat;

	/* fill in the hooks */
	memset(&hooks, 0, sizeof(hooks));
	hooks.init_hook 	= init_hook;
	hooks.read_hook 	= read_hook;
	hooks.message_hook 	= message_hook;	/* handle the ds_update call */

	root_stat.mode 	= S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH;
	root_stat.uid 	= 0;
	root_stat.gid 	= 0;
	root_stat.size 	= 0;
	root_stat.dev 	= NO_DEV;

	/* run VTreeFS */
	run_vtreefs(&hooks, 1024, 0, &root_stat, 0, BUF_SIZE);

	return 0;
}

