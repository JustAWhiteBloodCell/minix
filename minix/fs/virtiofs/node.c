/*
 * Cache of FUSE node IDs, by path.
 *
 * libsffs names files by path, but FUSE names them by node ID. To find the
 * node ID of a path, the driver sends one LOOKUP request per component.
 * This cache keeps the results for the time that the device permits
 * (entry_valid and attr_valid of each reply).
 *
 * Each successful LOOKUP (and CREATE, MKDIR) gives the driver one reference
 * to the node on the device. The cache counts these references and gives
 * them back with FORGET when it drops an entry.
 */

#include "inc.h"

#include <minix/sysutil.h>

#define NODE_SLOTS	256

struct node {
	char *path;		/* NULL: free slot */
	u64_t nodeid;
	u64_t nlookup;		/* references to give back with FORGET */
	clock_t entry_expiry;	/* ticks; after it, look the name up again */
	clock_t attr_expiry;	/* ticks; after it, get the attributes again */
	struct fuse_attr attr;
	unsigned long last_use;
};

static struct node nodes[NODE_SLOTS];
static unsigned long use_counter;
static struct fuse_attr root_attr;
static clock_t root_attr_expiry;

static clock_t
expiry(u64_t sec, u32_t nsec)
{
	u32_t hz = sys_hz();

	/* Limit the time, so that the tick counter cannot overflow. */
	if (sec > 3600)
		sec = 3600;
	return getticks() + (clock_t)(sec * hz + (u64_t)nsec * hz / 1000000000);
}

static int
expired(clock_t when)
{
	return (long)(getticks() - when) >= 0;
}

static void
drop(struct node *n)
{
	vq_forget(n->nodeid, n->nlookup);
	free(n->path);
	memset(n, 0, sizeof(*n));
}

static struct node *
find(const char *path)
{
	int i;

	for (i = 0; i < NODE_SLOTS; i++)
		if (nodes[i].path != NULL && !strcmp(nodes[i].path, path))
			return &nodes[i];
	return NULL;
}

static struct node *
alloc_slot(void)
{
	struct node *n, *oldest = NULL;
	int i;

	for (i = 0; i < NODE_SLOTS; i++) {
		n = &nodes[i];
		if (n->path == NULL)
			return n;
		if (oldest == NULL || n->last_use < oldest->last_use)
			oldest = n;
	}
	drop(oldest);
	return oldest;
}

/*
 * Remember the result of a LOOKUP, CREATE or MKDIR for a path. The reply
 * gave the driver one more reference to the node.
 */
int
node_add(const char *path, const struct fuse_entry_out *entry)
{
	struct node *n;
	char *copy;

	if ((n = find(path)) != NULL && n->nodeid != entry->nodeid) {
		drop(n);	/* The path now names another file. */
		n = NULL;
	}

	if (n == NULL) {
		if ((copy = strdup(path)) == NULL) {
			vq_forget(entry->nodeid, 1);
			return ENOMEM;
		}
		n = alloc_slot();
		n->path = copy;
		n->nodeid = entry->nodeid;
	}

	n->nlookup++;
	n->entry_expiry = expiry(entry->entry_valid, entry->entry_valid_nsec);
	n->attr_expiry = expiry(entry->attr_valid, entry->attr_valid_nsec);
	n->attr = entry->attr;
	n->last_use = ++use_counter;
	return OK;
}

static int
getattr(u64_t nodeid, struct fuse_attr *attr, clock_t *attr_expiry)
{
	struct fuse_getattr_in in;
	struct fuse_attr_out out;
	struct vq_req req;
	int r;

	memset(&in, 0, sizeof(in));
	memset(&req, 0, sizeof(req));
	req.opcode = FUSE_GETATTR;
	req.nodeid = nodeid;
	req.in = &in;
	req.in_len = sizeof(in);
	req.out = &out;
	req.out_len = sizeof(out);

	if ((r = vq_call(&req)) != OK)
		return r;
	*attr = out.attr;
	*attr_expiry = expiry(out.attr_valid, out.attr_valid_nsec);
	return OK;
}

/*
 * Return the node ID and the attributes of a path, relative to the root of
 * the share. The empty path is the root. attr can be NULL.
 */
int
node_resolve(const char *path, u64_t *nodeid, struct fuse_attr *attr)
{
	struct fuse_entry_out entry;
	struct vq_req req;
	struct node *n;
	const char *name;
	u64_t parent;
	int r;

	if (path[0] == '\0') {
		*nodeid = FUSE_ROOT_ID;
		if (attr == NULL)
			return OK;
		if (expired(root_attr_expiry) &&
		    (r = getattr(FUSE_ROOT_ID, &root_attr,
		    &root_attr_expiry)) != OK)
			return r;
		*attr = root_attr;
		return OK;
	}

	n = find(path);
	if (n == NULL || expired(n->entry_expiry)) {
		if ((r = node_resolve_parent(path, &parent, &name)) != OK)
			return r;

		memset(&req, 0, sizeof(req));
		req.opcode = FUSE_LOOKUP;
		req.nodeid = parent;
		req.name1 = name;
		req.out = &entry;
		req.out_len = sizeof(entry);

		if ((r = vq_call(&req)) != OK) {
			if (n != NULL)
				drop(n);
			return r;
		}
		if ((r = node_add(path, &entry)) != OK)
			return r;
		n = find(path);
		assert(n != NULL);
	} else if (attr != NULL && expired(n->attr_expiry)) {
		if ((r = getattr(n->nodeid, &n->attr, &n->attr_expiry)) != OK)
			return r;
	}

	n->last_use = ++use_counter;
	*nodeid = n->nodeid;
	if (attr != NULL)
		*attr = n->attr;
	return OK;
}

/*
 * Return the node ID of the directory that holds the last component of a
 * path, and a pointer to that component in the path.
 */
int
node_resolve_parent(const char *path, u64_t *parent, const char **name)
{
	char dir[PATH_MAX];
	const char *slash;
	size_t len;

	if ((slash = strrchr(path, '/')) == NULL) {
		*name = path;
		*parent = FUSE_ROOT_ID;
		return OK;
	}

	len = slash - path;
	if (len >= sizeof(dir))
		return ENAMETOOLONG;
	memcpy(dir, path, len);
	dir[len] = '\0';
	*name = slash + 1;
	return node_resolve(dir, parent, NULL);
}

/*
 * Forget a path and all paths below it, because a file was removed or
 * renamed.
 */
void
node_invalidate(const char *path)
{
	size_t len = strlen(path);
	int i;

	for (i = 0; i < NODE_SLOTS; i++) {
		if (nodes[i].path == NULL)
			continue;
		if (!strncmp(nodes[i].path, path, len) &&
		    (nodes[i].path[len] == '\0' || nodes[i].path[len] == '/'))
			drop(&nodes[i]);
	}
}

/*
 * Mark the cached attributes of a path as old, because the driver changed
 * the file.
 */
void
node_touch(const char *path)
{
	struct node *n;

	if (path[0] == '\0')
		root_attr_expiry = getticks();
	else if ((n = find(path)) != NULL)
		n->attr_expiry = getticks();
}

void
node_init(void)
{
	memset(nodes, 0, sizeof(nodes));
	root_attr_expiry = getticks();
}

void
node_cleanup(void)
{
	int i;

	for (i = 0; i < NODE_SLOTS; i++)
		if (nodes[i].path != NULL)
			drop(&nodes[i]);
}
