/*
 * The device lists of the drivers. A driver that makes its devices at run
 * time (the FreeBSD driver shim, make_dev(9)) publishes the list of its
 * devices as the DS memory key "devfs.LABEL", one line for each node:
 *
 *	c MINOR MODE UID GID NAME	a character device (MODE in octal)
 *	a NAME DEVICE			a link NAME to the device DEVICE
 *
 * devfs gives the nodes of the list the major of the driver. When the list
 * changes, devfs removes the nodes of the old list and adds those of the
 * new list. As in FreeBSD, an alias (make_dev_alias(9)) is a link.
 */
#include "devfs.h"
#include <stdlib.h>
#include <string.h>

#define LIST_MAX	65536

/* The list of the driver of each major, as devfs added it. */
static struct {
	char	*l_data;
	size_t	 l_len;
} lists[NR_DEVICES];

static char buf[LIST_MAX];

/*
 * Read a number in base 'base' and the space after it. Give FALSE if the
 * line has no such number.
 */
static int
number(char **p, int base, unsigned long *val)
{
	char *end;

	*val = strtoul(*p, &end, base);
	if (end == *p || *end != ' ')
		return FALSE;
	*p = end + 1;
	return TRUE;
}

/*
 * Add the node of one line of a list.
 */
static void
add_line(int major, char *line)
{
	char target[PATH_MAX], *name, *dev, *p;
	unsigned long minor, mode, uid, gid;

	if (line[0] == 'c' && line[1] == ' ') {
		p = line + 2;
		if (number(&p, 10, &minor) && number(&p, 8, &mode) &&
		    number(&p, 10, &uid) && number(&p, 10, &gid))
			(void)node_add(p, S_IFCHR | (mode & 07777), uid, gid,
			    makedev(major, minor), NULL, OWNER_LIST(major));
		return;
	}
	if (line[0] != 'a' || line[1] != ' ')
		return;
	name = line + 2;
	if ((dev = strchr(name, ' ')) == NULL)
		return;
	*dev++ = '\0';

	/* The target is relative to the directory of the link. */
	target[0] = '\0';
	for (p = name; (p = strchr(p, '/')) != NULL; p++)
		strlcat(target, "../", sizeof(target));
	if (strlcat(target, dev, sizeof(target)) >= sizeof(target))
		return;
	(void)node_add(name, S_IFLNK | 0755, 0, 0, NO_DEV, target,
	    OWNER_LIST(major));
}

/*
 * Read the device list of the driver with the label, which serves the
 * major. If the list changed, replace the nodes of the list.
 */
void
list_sync(int major, const char *label)
{
	char key[DS_MAX_KEYLEN], *line, *next;
	size_t len;

	snprintf(key, sizeof(key), "devfs.%s", label);
	len = sizeof(buf) - 1;
	if (ds_retrieve_mem(key, buf, &len) != OK)
		len = 0;
	buf[len] = '\0';
	len = strlen(buf);

	if (len == lists[major].l_len && (len == 0 ||
	    !memcmp(buf, lists[major].l_data, len)))
		return;

	node_del_owner(OWNER_LIST(major));
	free(lists[major].l_data);
	lists[major].l_data = NULL;
	lists[major].l_len = 0;
	if (len == 0)
		return;
	if ((lists[major].l_data = malloc(len)) == NULL)
		return;
	memcpy(lists[major].l_data, buf, len);
	lists[major].l_len = len;

	for (line = buf; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		add_line(major, line);
	}
}

/*
 * Forget the list of a major: its driver stopped.
 */
void
list_forget(int major)
{

	node_del_owner(OWNER_LIST(major));
	free(lists[major].l_data);
	lists[major].l_data = NULL;
	lists[major].l_len = 0;
}
