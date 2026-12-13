#ifndef _VIRTIOFS_PROTO_H
#define _VIRTIOFS_PROTO_H

/* One FUSE request, as vq_call() sends it to the device. */
struct vq_req {
	u32_t opcode;
	u64_t nodeid;

	const void *in;		/* request arguments, after the in header */
	size_t in_len;
	const char *name1;	/* optional NUL-terminated names after in */
	const char *name2;
	size_t data_out;	/* bytes of the data buffer to send (WRITE) */

	void *out;		/* reply arguments, after the out header */
	size_t out_len;
	size_t data_in;		/* bytes to receive into the data buffer */

	size_t got;		/* result: bytes of reply after the header */
};

/* vq.c */
int vq_init(const char *tag);
void vq_cleanup(void);
int vq_call(struct vq_req *req);
void vq_forget(u64_t nodeid, u64_t nlookup);
void vq_intr(void);
void vq_other(const message *m_ptr, int ipc_status);
char *vq_databuf(size_t *size);

/* node.c */
void node_init(void);
void node_cleanup(void);
int node_resolve(const char *path, u64_t *nodeid, struct fuse_attr *attr);
int node_resolve_parent(const char *path, u64_t *parent, const char **name);
int node_add(const char *path, const struct fuse_entry_out *entry);
void node_invalidate(const char *path);
void node_touch(const char *path);

/* ops.c */
extern const struct sffs_table virtiofs_table;
int linux_to_minix_errno(int linux_err);

#endif /* _VIRTIOFS_PROTO_H */
