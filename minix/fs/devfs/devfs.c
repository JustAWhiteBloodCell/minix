/*
 * devfs: the device file system on /dev. devfs shows a node for each device
 * that a driver serves. VFS publishes the DS key "vfs.dmap" each time its
 * device map changes; devfs then reads the map and adds or removes the
 * nodes of each major whose driver started or stopped. A driver can also
 * publish the list of its devices (the DS key "devfs.LABEL", list.c). A disk
 * driver publishes the DS key "disk.LABEL" when its drives or partition
 * tables change (blockdriver_changed()); devfs then probes its drives again
 * (disk.c).
 */
#include "devfs.h"
#include <minix/sysinfo.h>
#include <string.h>

#include "vfs/const.h"
#include "vfs/dmap.h"

#define NR_INODES	2048
#define BUF_SIZE	4096
#define DMAP_KEY	"vfs.dmap"
#define DS_KEYS		"(vfs\\.dmap|devfs\\..+|disk\\..+)"
#define DISK_KEY	"disk."

/* The driver of each major, as devfs saw it at the last scan. */
static struct {
	endpoint_t	m_driver;
	char		m_label[LABEL_MAX];
} majors[NR_DEVICES];

static struct dmap dmap_tab[NR_DEVICES];

static void
add_rules(int major, int always)
{
	const struct rule *r;
	size_t i;

	for (i = 0; i < nr_rules; i++) {
		r = &rules[i];
		if (r->r_always != always || (!always && r->r_major != major))
			continue;
		(void)node_add(r->r_name, r->r_mode, r->r_uid, r->r_gid,
		    S_ISLNK(r->r_mode) ? NO_DEV :
		    makedev(r->r_major, r->r_minor), r->r_link,
		    always ? OWNER_FIXED : major);
	}
}

/*
 * Read the device map of VFS. Remove the nodes of each major whose driver
 * stopped or changed its label, and add the nodes of each new driver. A
 * driver that restarts keeps its label: its nodes stay.
 */
static void
scan(void)
{
	struct dmap *dp;
	int major, low, r;

	if ((r = getsysinfo(VFS_PROC_NR, SI_DMAP_TAB, dmap_tab,
	    sizeof(dmap_tab))) != OK) {
		printf("devfs: cannot get the device map: %d\n", r);
		return;
	}

	for (major = 0; major < NR_DEVICES; major++) {
		dp = &dmap_tab[major];

		if (majors[major].m_driver != NONE && (dp->dmap_driver ==
		    NONE || strcmp(majors[major].m_label, dp->dmap_label))) {
			node_del_owner(major);
			list_forget(major);
			disk_forget(major);
			majors[major].m_driver = NONE;
		}
		if (majors[major].m_driver == NONE &&
		    dp->dmap_driver != NONE) {
			majors[major].m_driver = dp->dmap_driver;
			strlcpy(majors[major].m_label, dp->dmap_label,
			    sizeof(majors[major].m_label));
			add_rules(major, FALSE);
			disk_probe(major, dp->dmap_label);
		}
		majors[major].m_driver = dp->dmap_driver;
	}

	/* The device lists. A label that serves more than one major gives
	 * its list to the lowest major.
	 */
	for (major = 0; major < NR_DEVICES; major++) {
		if (majors[major].m_driver == NONE)
			continue;
		for (low = 0; low < major; low++)
			if (majors[low].m_driver != NONE &&
			    !strcmp(majors[low].m_label, majors[major].m_label))
				break;
		if (low == major)
			list_sync(major, majors[major].m_label);
	}
}

static void
init_hook(void)
{
	int major, r;

	for (major = 0; major < NR_DEVICES; major++)
		majors[major].m_driver = NONE;

	node_add_fixed_dir("pts");
	node_add_fixed_dir("shm");
	add_rules(0, TRUE);

	if ((r = ds_subscribe(DS_KEYS, DSF_INITIAL | DSF_OVERWRITE)) != OK)
		panic("devfs: cannot subscribe to %s: %d", DS_KEYS, r);

	scan();
}

/*
 * The drives of the disk driver with the label changed: probe them again.
 */
static void
disk_changed(const char *label)
{
	int major;

	for (major = 0; major < NR_DEVICES; major++) {
		if (majors[major].m_driver == NONE ||
		    strcmp(majors[major].m_label, label))
			continue;
		node_del_owner(major);
		add_rules(major, FALSE);
		disk_probe(major, label);
	}
}

/*
 * A notification of DS: the device map of VFS, a device list, or the drives
 * of a disk driver changed.
 */
static void
message_hook(message *m, int __unused ipc_status)
{
	char key[DS_MAX_KEYLEN];
	static char changed[NR_DEVICES][LABEL_MAX];
	endpoint_t owner;
	int i, n, type;

	if (m->m_source != DS_PROC_NR)
		return;

	n = 0;
	while (ds_check(key, &type, &owner) == OK) {
		if (strncmp(key, DISK_KEY, strlen(DISK_KEY)) || n == NR_DEVICES)
			continue;
		strlcpy(changed[n++], key + strlen(DISK_KEY), LABEL_MAX);
	}
	scan();
	for (i = 0; i < n; i++)
		disk_changed(changed[i]);
}

int
main(void)
{
	static struct fs_hooks hooks;
	static struct inode_stat root_stat;

	hooks.init_hook = init_hook;
	hooks.lookup_hook = node_lookup;
	hooks.rdlink_hook = node_rdlink;
	hooks.slink_hook = node_slink;
	hooks.mknod_hook = node_mknod;
	hooks.unlink_hook = node_unlink;
	hooks.chstat_hook = node_chstat;
	hooks.message_hook = message_hook;

	root_stat.mode = S_IFDIR | 0755;
	root_stat.uid = 0;
	root_stat.gid = 0;
	root_stat.size = 0;
	root_stat.dev = NO_DEV;

	run_vtreefs(&hooks, NR_INODES, 0, &root_stat, 0, BUF_SIZE);

	return 0;
}
