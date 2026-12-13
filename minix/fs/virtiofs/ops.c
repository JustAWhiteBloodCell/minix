/*
 * The libsffs operations of VIRTIOFS: each one maps to FUSE requests.
 */

#include "inc.h"

#include <stdlib.h>

struct vfile {
	u64_t nodeid;
	u64_t fh;
	u32_t flags;		/* Linux open flags */
	char *path;
};

struct vdir {
	char **names;
	u32_t *types;		/* DT_* values */
	unsigned int count;
};

/*
 * Linux errno values that the device can return, and their MINIX values.
 * Values 1 to 34 are the same in Linux and MINIX.
 */
static const struct { int linux_err, minix_err; } errno_map[] = {
	{ 35, EDEADLK },	{ 36, ENAMETOOLONG },	{ 37, ENOLCK },
	{ 38, ENOSYS },		{ 39, ENOTEMPTY },	{ 40, ELOOP },
	{ 61, ENODATA },	{ 75, EOVERFLOW },	{ 95, EOPNOTSUPP },
	{ 110, ETIMEDOUT },	{ 122, EDQUOT },
};

int
linux_to_minix_errno(int linux_err)
{
	unsigned int i;

	if (linux_err >= 1 && linux_err <= 34)
		return _SIGN linux_err;
	for (i = 0; i < __arraycount(errno_map); i++)
		if (errno_map[i].linux_err == linux_err)
			return errno_map[i].minix_err;
	return EIO;
}

static u32_t
linux_open_flags(int flags)
{
	u32_t lflags;

	switch (flags & O_ACCMODE) {
	case O_WRONLY:	lflags = LINUX_O_WRONLY; break;
	case O_RDWR:	lflags = LINUX_O_RDWR; break;
	default:	lflags = LINUX_O_RDONLY; break;
	}
	if (flags & O_CREAT)	lflags |= LINUX_O_CREAT;
	if (flags & O_EXCL)	lflags |= LINUX_O_EXCL;
	if (flags & O_TRUNC)	lflags |= LINUX_O_TRUNC;
	if (flags & O_APPEND)	lflags |= LINUX_O_APPEND;
	return lflags;
}

static void
to_sffs_attr(const struct fuse_attr *fa, struct sffs_attr *attr)
{
	/* Fill all fields; libsffs only uses the fields in a_mask. */
	attr->a_mode = fa->mode;
	attr->a_size = fa->size;
	attr->a_atime.tv_sec = fa->atime;
	attr->a_atime.tv_nsec = fa->atimensec;
	attr->a_mtime.tv_sec = fa->mtime;
	attr->a_mtime.tv_nsec = fa->mtimensec;
	attr->a_ctime.tv_sec = fa->ctime;
	attr->a_ctime.tv_nsec = fa->ctimensec;
	/* FUSE has no creation time. */
	attr->a_crtime = attr->a_ctime;
}

static void
init_req(struct vq_req *req, u32_t opcode, u64_t nodeid)
{
	memset(req, 0, sizeof(*req));
	req->opcode = opcode;
	req->nodeid = nodeid;
}

/* --- Files ---------------------------------------------------------- */

static int
create_file(const char *path, u32_t lflags, int mode, struct vfile *file)
{
	struct {
		struct fuse_entry_out entry;
		struct fuse_open_out open;
	} out;
	struct fuse_create_in in;
	struct vq_req req;
	const char *name;
	u64_t parent;
	int r;

	if ((r = node_resolve_parent(path, &parent, &name)) != OK)
		return r;

	memset(&in, 0, sizeof(in));
	in.flags = lflags;
	in.mode = S_IFREG | (mode & ALLPERMS);
	init_req(&req, FUSE_CREATE, parent);
	req.in = &in;
	req.in_len = sizeof(in);
	req.name1 = name;
	req.out = &out;
	req.out_len = sizeof(out);

	if ((r = vq_call(&req)) != OK)
		return r;

	node_touch(path);
	file->nodeid = out.entry.nodeid;
	file->fh = out.open.fh;
	return node_add(path, &out.entry);
}

static int
vfs_open(const char *path, int flags, int mode, sffs_file_t *handle)
{
	struct fuse_open_in in;
	struct fuse_open_out out;
	struct vq_req req;
	struct vfile *file;
	int r;

	if ((file = calloc(1, sizeof(*file))) == NULL)
		return ENOMEM;
	if ((file->path = strdup(path)) == NULL) {
		free(file);
		return ENOMEM;
	}
	file->flags = linux_open_flags(flags);

	if (flags & O_CREAT) {
		r = create_file(path, file->flags, mode, file);
	} else if ((r = node_resolve(path, &file->nodeid, NULL)) == OK) {
		memset(&in, 0, sizeof(in));
		in.flags = file->flags;
		init_req(&req, FUSE_OPEN, file->nodeid);
		req.in = &in;
		req.in_len = sizeof(in);
		req.out = &out;
		req.out_len = sizeof(out);
		if ((r = vq_call(&req)) == OK)
			file->fh = out.fh;
	}

	if (r != OK) {
		free(file->path);
		free(file);
		return r;
	}

	*handle = file;
	return OK;
}

static ssize_t
vfs_read(sffs_file_t handle, char *buf, size_t size, u64_t pos)
{
	struct vfile *file = handle;
	struct fuse_read_in in;
	struct vq_req req;
	size_t bufsize;
	char *data;
	int r;

	data = vq_databuf(&bufsize);
	size = MIN(size, bufsize);

	memset(&in, 0, sizeof(in));
	in.fh = file->fh;
	in.offset = pos;
	in.size = size;
	init_req(&req, FUSE_READ, file->nodeid);
	req.in = &in;
	req.in_len = sizeof(in);
	req.data_in = size;

	if ((r = vq_call(&req)) != OK)
		return r;

	/* libsffs normally reads into the data buffer itself (t_readbuf). */
	if (buf != data)
		memcpy(buf, data, req.got);
	return req.got;
}

static ssize_t
vfs_write(sffs_file_t handle, char *buf, size_t size, u64_t pos)
{
	struct vfile *file = handle;
	struct fuse_write_in in;
	struct fuse_write_out out;
	struct vq_req req;
	size_t bufsize;
	char *data;
	int r;

	data = vq_databuf(&bufsize);
	size = MIN(size, bufsize);
	if (buf != data)
		memcpy(data, buf, size);

	memset(&in, 0, sizeof(in));
	in.fh = file->fh;
	in.offset = pos;
	in.size = size;
	init_req(&req, FUSE_WRITE, file->nodeid);
	req.in = &in;
	req.in_len = sizeof(in);
	req.data_out = size;
	req.out = &out;
	req.out_len = sizeof(out);

	if ((r = vq_call(&req)) != OK)
		return r;

	node_touch(file->path);
	return out.size;
}

static int
vfs_close(sffs_file_t handle)
{
	struct vfile *file = handle;
	struct fuse_release_in in;
	struct vq_req req;
	int r;

	memset(&in, 0, sizeof(in));
	in.fh = file->fh;
	in.flags = file->flags;
	init_req(&req, FUSE_RELEASE, file->nodeid);
	req.in = &in;
	req.in_len = sizeof(in);
	r = vq_call(&req);

	free(file->path);
	free(file);
	return r;
}

static size_t
vfs_buf(char **ptr)
{
	size_t size;

	*ptr = vq_databuf(&size);
	return size;
}

/* --- Directories ---------------------------------------------------- */

static void
free_dir(struct vdir *dir)
{
	unsigned int i;

	for (i = 0; i < dir->count; i++)
		free(dir->names[i]);
	free(dir->names);
	free(dir->types);
	free(dir);
}

static int
add_entry(struct vdir *dir, const struct fuse_dirent *de)
{
	char **names;
	u32_t *types;
	char *name;

	if ((name = malloc(de->namelen + 1)) == NULL)
		return ENOMEM;
	memcpy(name, de->name, de->namelen);
	name[de->namelen] = '\0';

	names = realloc(dir->names, (dir->count + 1) * sizeof(*names));
	if (names != NULL)
		dir->names = names;
	types = realloc(dir->types, (dir->count + 1) * sizeof(*types));
	if (types != NULL)
		dir->types = types;
	if (names == NULL || types == NULL) {
		free(name);
		return ENOMEM;
	}

	dir->names[dir->count] = name;
	dir->types[dir->count] = de->type;
	dir->count++;
	return OK;
}

/*
 * Read the whole directory. libsffs asks for entries by index, and FUSE
 * offsets are not indexes, so it is easiest to keep a copy.
 */
static int
read_dir(u64_t nodeid, u64_t fh, struct vdir *dir)
{
	const struct fuse_dirent *de;
	struct fuse_read_in in;
	struct vq_req req;
	size_t bufsize, pos;
	u64_t offset = 0;
	char *data;
	int r;

	data = vq_databuf(&bufsize);

	for (;;) {
		memset(&in, 0, sizeof(in));
		in.fh = fh;
		in.offset = offset;
		in.size = bufsize;
		init_req(&req, FUSE_READDIR, nodeid);
		req.in = &in;
		req.in_len = sizeof(in);
		req.data_in = bufsize;

		if ((r = vq_call(&req)) != OK)
			return r;
		if (req.got == 0)
			return OK;	/* end of directory */

		for (pos = 0; pos + FUSE_NAME_OFFSET <= req.got; ) {
			de = (const struct fuse_dirent *)(data + pos);
			if (de->namelen == 0 || pos + FUSE_NAME_OFFSET +
			    de->namelen > req.got)
				return EIO;
			if ((r = add_entry(dir, de)) != OK)
				return r;
			offset = de->off;
			pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + de->namelen);
		}
	}
}

static int
vfs_opendir(const char *path, sffs_dir_t *handle)
{
	struct fuse_open_in in;
	struct fuse_open_out out;
	struct fuse_release_in rel;
	struct vq_req req;
	struct vdir *dir;
	u64_t nodeid;
	int r, r2;

	if ((r = node_resolve(path, &nodeid, NULL)) != OK)
		return r;

	memset(&in, 0, sizeof(in));
	init_req(&req, FUSE_OPENDIR, nodeid);
	req.in = &in;
	req.in_len = sizeof(in);
	req.out = &out;
	req.out_len = sizeof(out);
	if ((r = vq_call(&req)) != OK)
		return r;

	if ((dir = calloc(1, sizeof(*dir))) == NULL)
		r = ENOMEM;
	else
		r = read_dir(nodeid, out.fh, dir);

	memset(&rel, 0, sizeof(rel));
	rel.fh = out.fh;
	init_req(&req, FUSE_RELEASEDIR, nodeid);
	req.in = &rel;
	req.in_len = sizeof(rel);
	r2 = vq_call(&req);

	if (r == OK)
		r = r2;
	if (r != OK) {
		if (dir != NULL)
			free_dir(dir);
		return r;
	}

	*handle = dir;
	return OK;
}

static int
vfs_readdir(sffs_dir_t handle, unsigned int index, char *buf, size_t size,
	struct sffs_attr *attr)
{
	struct vdir *dir = handle;

	if (index >= dir->count)
		return ENOENT;
	if (strlen(dir->names[index]) >= size)
		return ENAMETOOLONG;

	strcpy(buf, dir->names[index]);
	/* The directory entry gives only the file type. */
	attr->a_mode = (mode_t)dir->types[index] << 12;
	return OK;
}

static int
vfs_closedir(sffs_dir_t handle)
{
	free_dir(handle);
	return OK;
}

/* --- Attributes ----------------------------------------------------- */

static int
vfs_getattr(const char *path, struct sffs_attr *attr)
{
	struct fuse_attr fa;
	u64_t nodeid;
	int r;

	if ((r = node_resolve(path, &nodeid, &fa)) != OK)
		return r;
	to_sffs_attr(&fa, attr);
	return OK;
}

static int
vfs_setattr(const char *path, struct sffs_attr *attr)
{
	struct fuse_setattr_in in;
	struct fuse_attr_out out;
	struct vq_req req;
	u64_t nodeid;
	int r;

	if ((r = node_resolve(path, &nodeid, NULL)) != OK)
		return r;

	memset(&in, 0, sizeof(in));
	if (attr->a_mask & SFFS_ATTR_MODE) {
		in.valid |= FATTR_MODE;
		in.mode = attr->a_mode & ALLPERMS;
	}
	if (attr->a_mask & SFFS_ATTR_SIZE) {
		in.valid |= FATTR_SIZE;
		in.size = attr->a_size;
	}
	if (attr->a_mask & SFFS_ATTR_ATIME) {
		in.valid |= FATTR_ATIME;
		in.atime = attr->a_atime.tv_sec;
		in.atimensec = attr->a_atime.tv_nsec;
	}
	if (attr->a_mask & SFFS_ATTR_MTIME) {
		in.valid |= FATTR_MTIME;
		in.mtime = attr->a_mtime.tv_sec;
		in.mtimensec = attr->a_mtime.tv_nsec;
	}
	if (in.valid == 0)
		return OK;

	init_req(&req, FUSE_SETATTR, nodeid);
	req.in = &in;
	req.in_len = sizeof(in);
	req.out = &out;
	req.out_len = sizeof(out);
	r = vq_call(&req);
	node_touch(path);
	return r;
}

/* --- Names ---------------------------------------------------------- */

static int
vfs_mkdir(const char *path, int mode)
{
	struct fuse_mkdir_in in;
	struct fuse_entry_out out;
	struct vq_req req;
	const char *name;
	u64_t parent;
	int r;

	if ((r = node_resolve_parent(path, &parent, &name)) != OK)
		return r;

	memset(&in, 0, sizeof(in));
	in.mode = mode & ALLPERMS;
	init_req(&req, FUSE_MKDIR, parent);
	req.in = &in;
	req.in_len = sizeof(in);
	req.name1 = name;
	req.out = &out;
	req.out_len = sizeof(out);

	if ((r = vq_call(&req)) != OK)
		return r;
	return node_add(path, &out);
}

static int
remove_name(u32_t opcode, const char *path)
{
	struct vq_req req;
	const char *name;
	u64_t parent;
	int r;

	if ((r = node_resolve_parent(path, &parent, &name)) != OK)
		return r;

	init_req(&req, opcode, parent);
	req.name1 = name;
	r = vq_call(&req);
	node_invalidate(path);
	return r;
}

static int
vfs_unlink(const char *path)
{
	return remove_name(FUSE_UNLINK, path);
}

static int
vfs_rmdir(const char *path)
{
	return remove_name(FUSE_RMDIR, path);
}

static int
vfs_rename(const char *opath, const char *npath)
{
	struct fuse_rename_in in;
	struct vq_req req;
	const char *oname, *nname;
	u64_t oparent;
	int r;

	if ((r = node_resolve_parent(opath, &oparent, &oname)) != OK ||
	    (r = node_resolve_parent(npath, &in.newdir, &nname)) != OK)
		return r;

	init_req(&req, FUSE_RENAME, oparent);
	req.in = &in;
	req.in_len = sizeof(in);
	req.name1 = oname;
	req.name2 = nname;
	r = vq_call(&req);
	node_invalidate(opath);
	node_invalidate(npath);
	return r;
}

static int
vfs_queryvol(const char *path, u64_t *free, u64_t *total)
{
	struct fuse_statfs_out out;
	struct vq_req req;
	u64_t nodeid;
	u32_t unit;
	int r;

	if ((r = node_resolve(path, &nodeid, NULL)) != OK)
		return r;

	init_req(&req, FUSE_STATFS, nodeid);
	req.out = &out;
	req.out_len = sizeof(out);
	if ((r = vq_call(&req)) != OK)
		return r;

	unit = out.st.frsize ? out.st.frsize : out.st.bsize;
	*free = out.st.bavail * unit;
	*total = out.st.blocks * unit;
	return OK;
}

const struct sffs_table virtiofs_table = {
	.t_open		= vfs_open,
	.t_read		= vfs_read,
	.t_write	= vfs_write,
	.t_close	= vfs_close,

	.t_readbuf	= vfs_buf,
	.t_writebuf	= vfs_buf,

	.t_opendir	= vfs_opendir,
	.t_readdir	= vfs_readdir,
	.t_closedir	= vfs_closedir,

	.t_getattr	= vfs_getattr,
	.t_setattr	= vfs_setattr,

	.t_mkdir	= vfs_mkdir,
	.t_unlink	= vfs_unlink,
	.t_rmdir	= vfs_rmdir,
	.t_rename	= vfs_rename,

	.t_queryvol	= vfs_queryvol,

	.t_other	= vq_other,
};
