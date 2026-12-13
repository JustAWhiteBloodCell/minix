/*
 * Transport for FUSE requests over a virtio file system device.
 *
 * A virtio-fs device (virtio type 26) has one "hiprio" queue (index 0) for
 * FORGET requests and one or more request queues (index 1 and up). Each
 * request is a chain of descriptors: first the parts that the device reads
 * (header, arguments, data to write), then the parts that the device
 * writes (header, results, data that was read).
 *
 * The file server is single-threaded and libsffs calls the table functions
 * one at a time. Therefore this file uses one request queue and has one
 * request in progress at a time. It waits for the completion interrupt
 * with a receive from HARDWARE only, so other messages wait in the queue
 * of the process until the request is complete.
 */

#include "inc.h"

#define HIPRIO_QUEUE	0
#define REQUEST_QUEUE	1
#define NUM_QUEUES	2

#define TAG_LEN		36	/* virtio_fs_config.tag */
#define CFG_TAG		0	/* offsets in the device config space */
#define CFG_NUM_QUEUES	36

#define HDR_BUF_SIZE	4096	/* headers, arguments and two names */
#define DATA_BUF_SIZE	(128 * 1024)

static struct virtio_device *dev;
static u64_t next_unique = 1;

struct dma_buf {
	char *vaddr;
	phys_bytes paddr;
	size_t size;
};

static struct dma_buf req_buf, rep_buf, data_buf, forget_buf;
static size_t data_size;	/* usable part of data_buf */

static int
dma_alloc(struct dma_buf *buf, size_t size)
{
	buf->vaddr = alloc_contig(size, AC_ALIGN4K, &buf->paddr);
	if (buf->vaddr == NULL)
		return ENOMEM;
	buf->size = size;
	memset(buf->vaddr, 0, size);
	return OK;
}

static void
dma_free(struct dma_buf *buf)
{
	if (buf->vaddr != NULL)
		free_contig(buf->vaddr, buf->size);
	buf->vaddr = NULL;
}

static void
free_bufs(void)
{
	dma_free(&req_buf);
	dma_free(&rep_buf);
	dma_free(&forget_buf);
	dma_free(&data_buf);
}

static void
add_buf(struct vumap_phys *vp, int *n, phys_bytes addr, size_t len,
	int writable)
{
	assert(!(addr & 1));
	vp[*n].vp_addr = addr | (writable ? 1 : 0);
	vp[*n].vp_size = len;
	(*n)++;
}

/*
 * Wait until the device returns the request on the given queue.
 */
static void
wait_for(int qidx, size_t *len)
{
	message m;
	void *data;
	int r, ipc_status;

	while (virtio_from_queue(dev, qidx, &data, len) != 0) {
		if ((r = sef_receive_status(HARDWARE, &m, &ipc_status)) != OK)
			panic("virtiofs: receive failed: %d", r);
		vq_intr();
	}
}

/*
 * Handle an interrupt. Read the ISR to clear it, and enable the IRQ again at
 * once. The kernel keeps a shared IRQ line masked until all drivers on the
 * line enable it again, so an IRQ that stays disabled also stops the other
 * devices on the line (for example a virtio-blk disk).
 */
void
vq_intr(void)
{
	(void)virtio_had_irq(dev);
	virtio_irq_enable(dev);
}

/*
 * Handle a message that is not a file system request. While virtiofs waits
 * for VFS, interrupts can still come from other devices on a shared IRQ line.
 */
void
vq_other(const message *m_ptr, int ipc_status)
{
	if (is_ipc_notify(ipc_status) && m_ptr->m_source == HARDWARE)
		vq_intr();
}

/*
 * Send one request to the device and wait for the reply. Return OK or a
 * MINIX error code.
 */
int
vq_call(struct vq_req *req)
{
	struct vumap_phys vp[4];
	struct fuse_in_header *ih;
	struct fuse_out_header *oh;
	size_t len, pos, names, total;
	int n = 0;

	names = (req->name1 ? strlen(req->name1) + 1 : 0) +
		(req->name2 ? strlen(req->name2) + 1 : 0);
	pos = sizeof(*ih) + req->in_len;
	if (pos + names > req_buf.size ||
	    sizeof(*oh) + req->out_len > rep_buf.size ||
	    req->data_out > data_size || req->data_in > data_size)
		return EINVAL;

	/* Build the device-readable part. */
	ih = (struct fuse_in_header *)req_buf.vaddr;
	memset(ih, 0, sizeof(*ih));
	if (req->in_len > 0)
		memcpy(req_buf.vaddr + sizeof(*ih), req->in, req->in_len);
	if (req->name1) {
		strcpy(req_buf.vaddr + pos, req->name1);
		pos += strlen(req->name1) + 1;
	}
	if (req->name2) {
		strcpy(req_buf.vaddr + pos, req->name2);
		pos += strlen(req->name2) + 1;
	}
	ih->len = pos + req->data_out;
	ih->opcode = req->opcode;
	ih->unique = next_unique++;
	ih->nodeid = req->nodeid;

	add_buf(vp, &n, req_buf.paddr, pos, FALSE);
	if (req->data_out > 0)
		add_buf(vp, &n, data_buf.paddr, req->data_out, FALSE);

	/* Then the device-writable part. */
	oh = (struct fuse_out_header *)rep_buf.vaddr;
	memset(oh, 0, sizeof(*oh));
	add_buf(vp, &n, rep_buf.paddr, sizeof(*oh) + req->out_len, TRUE);
	if (req->data_in > 0)
		add_buf(vp, &n, data_buf.paddr, req->data_in, TRUE);

	virtio_to_queue(dev, REQUEST_QUEUE, vp, n, req);
	wait_for(REQUEST_QUEUE, &total);

	if (total < sizeof(*oh) || oh->unique != ih->unique) {
		printf("virtiofs: bad reply to opcode %u\n", req->opcode);
		return EIO;
	}
	if (oh->error != 0)
		return linux_to_minix_errno(-oh->error);

	/* Copy the arguments out. The data stays in the data buffer. */
	len = MIN(oh->len, total) - sizeof(*oh);
	if (req->out_len > 0)
		memcpy(req->out, rep_buf.vaddr + sizeof(*oh),
			MIN(len, req->out_len));
	req->got = len;
	return OK;
}

/*
 * Tell the device that the driver forgets nlookup references to a node.
 * FORGET has no reply, but the driver must wait until the device is done
 * with the buffer.
 */
void
vq_forget(u64_t nodeid, u64_t nlookup)
{
	struct vumap_phys vp[1];
	struct fuse_in_header *ih;
	struct fuse_forget_in *fi;
	size_t len;
	int n = 0;

	if (nodeid == FUSE_ROOT_ID || nlookup == 0)
		return;

	ih = (struct fuse_in_header *)forget_buf.vaddr;
	fi = (struct fuse_forget_in *)(ih + 1);
	memset(ih, 0, sizeof(*ih) + sizeof(*fi));
	ih->len = sizeof(*ih) + sizeof(*fi);
	ih->opcode = FUSE_FORGET;
	ih->unique = next_unique++;
	ih->nodeid = nodeid;
	fi->nlookup = nlookup;

	add_buf(vp, &n, forget_buf.paddr, ih->len, FALSE);
	virtio_to_queue(dev, HIPRIO_QUEUE, vp, n, ih);
	wait_for(HIPRIO_QUEUE, &len);
}

char *
vq_databuf(size_t *size)
{
	*size = data_size;
	return data_buf.vaddr;
}

static int
find_device(const char *tag)
{
	char devtag[TAG_LEN + 1];
	int skip, i;

	for (skip = 0; ; skip++) {
		dev = virtio_setup_device(VIRTIO_TYPE_FS, "virtiofs", NULL, 0,
			1, skip);
		if (dev == NULL)
			return ENXIO;

		for (i = 0; i < TAG_LEN; i++)
			devtag[i] = virtio_sread8(dev, CFG_TAG + i);
		devtag[TAG_LEN] = 0;

		if (!strcmp(devtag, tag))
			return OK;

		/* Not this one; let the next lookup try the next device. */
		virtio_reset_device(dev);
		virtio_free_device(dev);
		dev = NULL;
	}
}

static int
fuse_init(void)
{
	struct fuse_init_in in;
	struct fuse_init_out out;
	struct vq_req req;
	int r;

	memset(&in, 0, sizeof(in));
	in.major = FUSE_KERNEL_VERSION;
	in.minor = FUSE_KERNEL_MINOR_VERSION;

	memset(&req, 0, sizeof(req));
	memset(&out, 0, sizeof(out));
	req.opcode = FUSE_INIT;
	req.in = &in;
	req.in_len = sizeof(in);
	req.out = &out;
	req.out_len = sizeof(out);

	if ((r = vq_call(&req)) != OK)
		return r;

	if (out.major != FUSE_KERNEL_VERSION) {
		printf("virtiofs: unsupported FUSE version %u.%u\n",
			out.major, out.minor);
		return EPROTO;
	}

	/* The device can limit the size of one write. */
	if (out.max_write > 0 && out.max_write < data_size)
		data_size = out.max_write;

	return OK;
}

/*
 * Find the device with the given tag and start a FUSE session on it.
 */
int
vq_init(const char *tag)
{
	int r;

	if (strlen(tag) == 0 || strlen(tag) > TAG_LEN) {
		printf("virtiofs: invalid tag\n");
		return EINVAL;
	}

	if ((r = find_device(tag)) != OK) {
		printf("virtiofs: no device with tag '%s'\n", tag);
		return r;
	}

	if (!virtio_is_modern(dev)) {
		printf("virtiofs: device is not a virtio 1.0 device\n");
		r = ENXIO;
		goto err_free_device;
	}

	if ((r = virtio_alloc_queues(dev, NUM_QUEUES)) != OK)
		goto err_free_device;

	if ((r = dma_alloc(&req_buf, HDR_BUF_SIZE)) != OK ||
	    (r = dma_alloc(&rep_buf, HDR_BUF_SIZE)) != OK ||
	    (r = dma_alloc(&forget_buf, HDR_BUF_SIZE)) != OK ||
	    (r = dma_alloc(&data_buf, DATA_BUF_SIZE)) != OK)
		goto err_free_bufs;
	data_size = DATA_BUF_SIZE;

	virtio_device_ready(dev);

	if ((r = fuse_init()) == OK)
		return OK;

err_free_bufs:
	virtio_reset_device(dev);
	free_bufs();
	virtio_free_queues(dev);
err_free_device:
	virtio_free_device(dev);
	dev = NULL;
	return r;
}

void
vq_cleanup(void)
{
	if (dev == NULL)
		return;

	virtio_reset_device(dev);
	free_bufs();
	virtio_free_queues(dev);
	virtio_free_device(dev);
	dev = NULL;
}
