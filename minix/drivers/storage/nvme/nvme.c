/*
 * nvme: a block driver for NVM Express controllers.
 *
 * The driver uses namespace 1 of one controller. It makes one admin queue
 * pair and one I/O queue pair, and it uses the pin interrupt of the PCI
 * function. Each worker thread of libblockdriver has at most one command in
 * the I/O queue: the command identifier is the thread identifier.
 *
 * A transfer gives the pages of the client to the controller with PRP
 * entries (physical region pages). PRP entries have rules: only the first
 * entry of a command can start inside a page, and each entry except the
 * last ends at the end of a page. The driver puts the physical segments of
 * the client into as few commands as these rules permit. If a request does
 * not agree with the rules or with the block size of the namespace, the
 * driver copies the data through a bounce buffer.
 */
#include <minix/drivers.h>
#include <minix/blockdriver_mt.h>
#include <minix/drvlib.h>
#include <minix/sysutil.h>
#include <machine/pci.h>
#include <sys/ioc_disk.h>
#include <sys/mman.h>
#include <assert.h>

#include "nvme.h"

#define NVME_THREADS		8	/* worker threads, and I/O commands */
#define NVME_ADMIN_ENTRIES	16	/* entries of the admin queues */
#define NVME_IO_ENTRIES		32	/* entries of the I/O queues at most */
#define NVME_PAGE		4096	/* memory page size of the controller */
#define NVME_PRP_LIST		(NVME_PAGE / sizeof(u64_t))
#define NVME_MAX_PIECES		(1 + NVME_PRP_LIST)	/* pages per command */
#define NVME_BOUNCE		(64 * 1024)	/* bounce buffer per thread */
#define NVME_MAX_PHYS		(NR_IOREQS + 64)	/* segments per mapping */
#define NVME_SECTOR		512	/* sector size of libblockdriver */

#define dprintf(s) do { printf("nvme: "); printf s; printf("\n"); } while (0)

#define barrier()	__asm__ __volatile__("" ::: "memory")

/* A contiguous physical range in one page of memory. */
struct nvme_piece {
	phys_bytes addr;
	size_t size;
};

/* A command that the driver builds from pieces. */
struct nvme_build {
	struct nvme_piece piece[NVME_MAX_PIECES];
	unsigned int count;
	size_t bytes;
};

/*
 * The state of the transfer of one worker thread. It is too large for the
 * stack of a thread (STACK_SIZE of libblockdriver), thus it is static.
 */
struct nvme_work {
	struct vumap_vir vir[NR_IOREQS];	/* the client vector */
	struct vumap_phys phys[NVME_MAX_PHYS];	/* its physical ranges */
	struct nvme_build build;		/* the next command */
};

/* A queue pair: a submission queue and a completion queue. */
struct nvme_queue {
	unsigned int id;		/* queue identifier */
	unsigned int entries;		/* number of entries */
	struct nvme_sqe *sq;		/* submission queue */
	phys_bytes sq_phys;
	volatile struct nvme_cqe *cq;	/* completion queue */
	phys_bytes cq_phys;
	unsigned int sq_tail;		/* next free submission entry */
	unsigned int cq_head;		/* next completion entry to look at */
	unsigned int phase;		/* phase tag of new completions */
};

static volatile u8_t *regs;		/* registers of the controller */
static unsigned int dstrd;		/* doorbell stride */
static unsigned int timeout_ms;		/* time limit to become ready */
static int irq, irq_hook, irq_msi;
static unsigned int pending;		/* I/O commands without a completion */
static int alarm_set;			/* the watchdog alarm is set */
static int lost_reported;		/* lost interrupts were reported */
static unsigned long done_count;	/* I/O completions taken */
static int watch_ready;			/* a completion was ready at the alarm */
static unsigned long watch_count;	/* done_count at that alarm */

static struct nvme_queue adminq, ioq;

static u8_t *ident;			/* identify data */
static phys_bytes ident_phys;

static struct nvme_work work[NVME_THREADS];

static u64_t *prp_list;			/* one PRP list page per thread */
static phys_bytes prp_list_phys;

static u8_t *bounce;			/* one bounce buffer per thread */
static phys_bytes bounce_phys;

static u64_t ns_blocks;			/* size of namespace 1 in blocks */
static unsigned int lba_size;		/* block size of namespace 1 */
static size_t max_transfer;		/* bytes in one command at most */
static int write_cache;			/* volatile write cache present */

static u16_t done_status[NVME_THREADS];	/* status of the last command */

static int open_count, terminating;
static struct device part[DEV_PER_DRIVE];
static struct device subpart[SUB_PER_DRIVE];

static int nvme_open(devminor_t minor, int access);
static int nvme_close(devminor_t minor);
static ssize_t nvme_transfer(devminor_t minor, int do_write, u64_t position,
	endpoint_t endpt, iovec_t *iovec, unsigned int count, int flags);
static int nvme_ioctl(devminor_t minor, unsigned long request,
	endpoint_t endpt, cp_grant_id_t grant, endpoint_t user_endpt);
static struct device *nvme_part(devminor_t minor);
static void nvme_intr(unsigned int mask);
static void nvme_alarm(clock_t stamp);
static int nvme_device(devminor_t minor, device_id_t *id);

static struct blockdriver nvme_dtab = {
	.bdr_type	= BLOCKDRIVER_TYPE_DISK,
	.bdr_open	= nvme_open,
	.bdr_close	= nvme_close,
	.bdr_transfer	= nvme_transfer,
	.bdr_ioctl	= nvme_ioctl,
	.bdr_part	= nvme_part,
	.bdr_intr	= nvme_intr,
	.bdr_alarm	= nvme_alarm,
	.bdr_device	= nvme_device
};

/*
 * Register access.
 */
static u32_t
reg_read(unsigned int off)
{
	return *(volatile u32_t *)(regs + off);
}

static void
reg_write(unsigned int off, u32_t value)
{
	*(volatile u32_t *)(regs + off) = value;
}

static u64_t
reg_read64(unsigned int off)
{
	return (u64_t)reg_read(off) | ((u64_t)reg_read(off + 4) << 32);
}

static void
reg_write64(unsigned int off, u64_t value)
{
	reg_write(off, (u32_t)value);
	reg_write(off + 4, (u32_t)(value >> 32));
}

static void
sq_doorbell(struct nvme_queue *q)
{
	reg_write(NVME_REG_DBS + (2 * q->id) * (4 << dstrd), q->sq_tail);
}

static void
cq_doorbell(struct nvme_queue *q)
{
	reg_write(NVME_REG_DBS + (2 * q->id + 1) * (4 << dstrd), q->cq_head);
}

/*
 * Wait until (CSTS & mask) == value, for the time limit of the controller.
 */
static int
wait_status(u32_t mask, u32_t value)
{
	unsigned int ms;

	for (ms = 0; ms < timeout_ms; ms++) {
		if ((reg_read(NVME_REG_CSTS) & mask) == value)
			return OK;
		micro_delay(1000);
	}
	return ETIMEDOUT;
}

/*
 * Allocate the memory of a queue pair with 'entries' entries.
 */
static void
queue_alloc(struct nvme_queue *q, unsigned int id, unsigned int entries)
{
	size_t sq_size, cq_size;

	memset(q, 0, sizeof(*q));
	q->id = id;
	q->entries = entries;
	q->phase = 1;

	sq_size = roundup(entries * sizeof(struct nvme_sqe), NVME_PAGE);
	cq_size = roundup(entries * sizeof(struct nvme_cqe), NVME_PAGE);
	if ((q->sq = alloc_contig(sq_size, AC_ALIGN4K, &q->sq_phys)) == NULL ||
	    (q->cq = alloc_contig(cq_size, AC_ALIGN4K, &q->cq_phys)) == NULL)
		panic("nvme: unable to allocate queue memory");
	memset(q->sq, 0, sq_size);
	memset((void *)q->cq, 0, cq_size);
}

/*
 * Put a command in the submission queue of 'q', and tell the controller.
 */
static void
queue_submit(struct nvme_queue *q, const struct nvme_sqe *sqe)
{
	q->sq[q->sq_tail] = *sqe;
	q->sq_tail = (q->sq_tail + 1) % q->entries;
	barrier();
	sq_doorbell(q);
}

/*
 * Return TRUE if 'q' has a completion that the driver did not take.
 */
static int
queue_ready(struct nvme_queue *q)
{
	return NVME_CQE_PHASE(&q->cq[q->cq_head]) == q->phase;
}

/*
 * Take the next completion of 'q', if there is one. Return TRUE if there
 * was a completion.
 */
static int
queue_complete(struct nvme_queue *q, struct nvme_cqe *cqe)
{
	volatile struct nvme_cqe *e = &q->cq[q->cq_head];

	if (NVME_CQE_PHASE(e) != q->phase)
		return FALSE;
	barrier();
	*cqe = *e;
	if (++q->cq_head == q->entries) {
		q->cq_head = 0;
		q->phase = !q->phase;
	}
	return TRUE;
}

/*
 * Run an admin command and wait for its completion by polling. The driver
 * runs admin commands only when it starts and when it stops.
 */
static int
admin_command(struct nvme_sqe *sqe)
{
	struct nvme_cqe cqe;
	unsigned int ms;

	sqe->cid = 0xffff;
	queue_submit(&adminq, sqe);

	for (ms = 0; ms < timeout_ms; ms++) {
		if (queue_complete(&adminq, &cqe)) {
			cq_doorbell(&adminq);
			if (NVME_CQE_STATUS(&cqe) != 0) {
				dprintf(("admin command %02x: status %x",
				    sqe->opcode, NVME_CQE_STATUS(&cqe)));
				return EIO;
			}
			return OK;
		}
		micro_delay(1000);
	}
	dprintf(("admin command %02x: no completion", sqe->opcode));
	return ETIMEDOUT;
}

static int
identify(u32_t nsid, u32_t cns)
{
	struct nvme_sqe sqe;

	memset(&sqe, 0, sizeof(sqe));
	sqe.opcode = NVME_ADM_IDENTIFY;
	sqe.nsid = nsid;
	sqe.prp1 = ident_phys;
	sqe.cdw10 = cns;
	return admin_command(&sqe);
}

/*
 * Find the PCI function of instance 'skip', map its registers, and select its
 * interrupt: an MSI if 'use_msi' and the device can, else its INTx line.
 */
static void
nvme_probe(int skip, int use_msi)
{
	phys_bytes base, size;
	int r, devind, ioflag;
	u16_t vid, did;

	pci_init();
	if ((r = pci_first_dev(&devind, &vid, &did)) <= 0)
		panic("nvme: no device found");
	while (skip--)
		if ((r = pci_next_dev(&devind, &vid, &did)) <= 0)
			panic("nvme: no device found");
	pci_reserve(devind);

	if ((r = pci_get_bar(devind, PCI_BAR, &base, &size, &ioflag)) != OK)
		panic("nvme: unable to get BAR 0: %d", r);
	if (ioflag || size < NVME_REG_DBS + 8)
		panic("nvme: BAR 0 is not a register area");

	/* Memory space and bus mastering. */
	pci_attr_w16(devind, PCI_CR, pci_attr_r16(devind, PCI_CR) |
	    PCI_CR_MEM_EN | PCI_CR_MAST_EN);

	regs = (volatile u8_t *)vm_map_phys(SELF, (void *)base, size);
	if (regs == MAP_FAILED)
		panic("nvme: unable to map the registers");

	/*
	 * Use a message signaled interrupt (MSI) if the device and the system
	 * can. The INTx line of a controller can be shared with a device
	 * without a driver, or stay quiet while the controller has
	 * completions to report.
	 */
	irq_msi = use_msi && pci_msi_enable(devind, &irq) == OK;
	if (!irq_msi)
		irq = pci_attr_r8(devind, PCI_ILR);

	printf("nvme: controller %04x:%04x, IRQ %d%s\n", vid, did, irq,
	    irq_msi ? " (MSI)" : "");
}

/*
 * Reset the controller and make the admin queues.
 */
static void
nvme_enable(void)
{
	u64_t cap;
	int r;

	cap = reg_read64(NVME_REG_CAP);
	dstrd = NVME_CAP_DSTRD(cap);
	timeout_ms = MAX(NVME_CAP_TO(cap), 1) * 500;
	if (!NVME_CAP_CSS_NVM(cap))
		panic("nvme: the controller has no NVM command set");
	if (NVME_CAP_MPSMIN(cap) != 0)
		panic("nvme: the controller does not support 4 KB pages");

	/* Disable the controller, then wait until it is not ready. */
	if (reg_read(NVME_REG_CC) & NVME_CC_EN) {
		reg_write(NVME_REG_CC, reg_read(NVME_REG_CC) & ~NVME_CC_EN);
		if ((r = wait_status(NVME_CSTS_RDY, 0)) != OK)
			panic("nvme: the controller does not stop");
	}

	queue_alloc(&adminq, 0, NVME_ADMIN_ENTRIES);
	reg_write(NVME_REG_AQA, ((NVME_ADMIN_ENTRIES - 1) << 16) |
	    (NVME_ADMIN_ENTRIES - 1));
	reg_write64(NVME_REG_ASQ, adminq.sq_phys);
	reg_write64(NVME_REG_ACQ, adminq.cq_phys);

	/* Mask the pin interrupt until the I/O queues exist. */
	reg_write(NVME_REG_INTMS, 0x1);

	reg_write(NVME_REG_CC, NVME_CC_EN | NVME_CC_CSS_NVM | NVME_CC_MPS(0) |
	    NVME_CC_AMS_RR | NVME_CC_IOSQES(6) | NVME_CC_IOCQES(4));
	if ((r = wait_status(NVME_CSTS_RDY | NVME_CSTS_CFS,
	    NVME_CSTS_RDY)) != OK)
		panic("nvme: the controller does not become ready");

	/* The size of the I/O queues. */
	ioq.entries = MIN(NVME_IO_ENTRIES, NVME_CAP_MQES(cap) + 1);
	if (ioq.entries < NVME_THREADS + 1)
		panic("nvme: the I/O queues are too small (%u)", ioq.entries);
}

/*
 * Identify the controller and namespace 1.
 */
static void
nvme_identify(void)
{
	char model[41];
	unsigned int mdts, flbas, lbads, i;
	u32_t lbaf;

	if ((ident = alloc_contig(NVME_PAGE, AC_ALIGN4K, &ident_phys)) == NULL)
		panic("nvme: unable to allocate memory");

	if (identify(0, NVME_CNS_CONTROLLER) != OK)
		panic("nvme: unable to identify the controller");
	memcpy(model, &ident[NVME_IDC_MN], 40);
	for (i = 40; i > 0 && (model[i - 1] == ' ' || model[i - 1] == '\0');
	    i--)
		;
	model[i] = '\0';
	mdts = ident[NVME_IDC_MDTS];
	write_cache = ident[NVME_IDC_VWC] & 0x1;
	if (*(u32_t *)&ident[NVME_IDC_NN] < 1)
		panic("nvme: the controller has no namespaces");

	/* Pieces of a command at most, and the limit of the controller. */
	max_transfer = (NVME_MAX_PIECES - 1) * NVME_PAGE;
	if (mdts != 0 && mdts < 20)
		max_transfer = MIN(max_transfer, (size_t)NVME_PAGE << mdts);

	if (identify(1, NVME_CNS_NAMESPACE) != OK)
		panic("nvme: unable to identify namespace 1");
	ns_blocks = *(u64_t *)&ident[NVME_IDN_NSZE];
	flbas = ident[NVME_IDN_FLBAS] & 0xf;
	lbaf = *(u32_t *)&ident[NVME_IDN_LBAF + 4 * flbas];
	if ((lbaf & 0xffff) != 0)
		panic("nvme: namespace 1 has metadata in its blocks");
	lbads = (lbaf >> 16) & 0xff;
	if (lbads < 9 || lbads > 12)
		panic("nvme: block size 2^%u is not supported", lbads);
	lba_size = 1U << lbads;

	/* The number of blocks of one command is a 16-bit field. */
	max_transfer = MIN(max_transfer, (size_t)lba_size * 65536);

	printf("nvme: %s, %llu blocks of %u bytes%s\n", model,
	    (unsigned long long)ns_blocks, lba_size,
	    write_cache ? ", write cache" : "");
}

/*
 * Make the I/O queue pair, and enable the interrupt.
 */
static void
nvme_create_io_queues(void)
{
	struct nvme_sqe sqe;
	int r;

	queue_alloc(&ioq, 1, ioq.entries);

	memset(&sqe, 0, sizeof(sqe));
	sqe.opcode = NVME_ADM_CREATE_CQ;
	sqe.prp1 = ioq.cq_phys;
	sqe.cdw10 = ((ioq.entries - 1) << 16) | ioq.id;
	sqe.cdw11 = NVME_QUEUE_IEN | NVME_QUEUE_PC;	/* vector 0 */
	if (admin_command(&sqe) != OK)
		panic("nvme: unable to create the I/O completion queue");

	memset(&sqe, 0, sizeof(sqe));
	sqe.opcode = NVME_ADM_CREATE_SQ;
	sqe.prp1 = ioq.sq_phys;
	sqe.cdw10 = ((ioq.entries - 1) << 16) | ioq.id;
	sqe.cdw11 = (ioq.id << 16) | NVME_QUEUE_PC;
	if (admin_command(&sqe) != OK)
		panic("nvme: unable to create the I/O submission queue");

	prp_list = alloc_contig(NVME_THREADS * NVME_PAGE, AC_ALIGN4K,
	    &prp_list_phys);
	bounce = alloc_contig(NVME_THREADS * NVME_BOUNCE, AC_ALIGN4K,
	    &bounce_phys);
	if (prp_list == NULL || bounce == NULL)
		panic("nvme: unable to allocate memory");

	irq_hook = 0;
	if ((r = sys_irqsetpolicy(irq, 0, &irq_hook)) != OK)
		panic("nvme: unable to register IRQ %d: %d", irq, r);
	if ((r = sys_irqenable(&irq_hook)) != OK)
		panic("nvme: unable to enable IRQ %d: %d", irq, r);
	reg_write(NVME_REG_INTMC, 0x1);
}

/*
 * Stop the controller with a normal shutdown, so that it writes its cache
 * to the medium.
 */
static void
nvme_shutdown(void)
{
	reg_write(NVME_REG_CC, (reg_read(NVME_REG_CC) & ~NVME_CC_SHN_MASK) |
	    NVME_CC_SHN_NORMAL);
	if (wait_status(NVME_CSTS_SHST_MASK, NVME_CSTS_SHST_DONE) != OK)
		dprintf(("the shutdown does not complete"));
}

/*
 * Run one I/O command for the current thread, and wait for its completion.
 */
static int
io_command(struct nvme_sqe *sqe)
{
	thread_id_t tid = blockdriver_mt_get_tid();

	assert(tid < NVME_THREADS);
	sqe->cid = tid;
	sqe->nsid = 1;
	pending++;
	if (!alarm_set && sys_setalarm(sys_hz(), FALSE) == OK)
		alarm_set = TRUE;
	queue_submit(&ioq, sqe);

	blockdriver_mt_sleep();

	if (done_status[tid] != 0) {
		dprintf(("command %02x: status %x", sqe->opcode,
		    done_status[tid]));
		return EIO;
	}
	return OK;
}

/*
 * Read or write 'nblocks' blocks from block 'lba', with the pages of 'b'.
 */
static int
io_rw(int do_write, u64_t lba, struct nvme_build *b)
{
	thread_id_t tid = blockdriver_mt_get_tid();
	struct nvme_sqe sqe;
	unsigned int i;
	u32_t nblocks;

	assert(b->count > 0 && b->bytes % lba_size == 0);
	nblocks = b->bytes / lba_size;

	memset(&sqe, 0, sizeof(sqe));
	sqe.opcode = do_write ? NVME_CMD_WRITE : NVME_CMD_READ;
	sqe.prp1 = b->piece[0].addr;
	if (b->count == 2)
		sqe.prp2 = b->piece[1].addr;
	else if (b->count > 2) {
		for (i = 1; i < b->count; i++)
			prp_list[tid * NVME_PRP_LIST + i - 1] = b->piece[i].addr;
		sqe.prp2 = prp_list_phys + tid * NVME_PAGE;
	}
	sqe.cdw10 = (u32_t)lba;
	sqe.cdw11 = (u32_t)(lba >> 32);
	sqe.cdw12 = nblocks - 1;
	return io_command(&sqe);
}

static int
nvme_flush(void)
{
	struct nvme_sqe sqe;

	if (!write_cache)
		return OK;
	memset(&sqe, 0, sizeof(sqe));
	sqe.opcode = NVME_CMD_FLUSH;
	return io_command(&sqe);
}

/*
 * Add a physical range to the command in 'b'. Return FALSE if the PRP rules
 * or the size limit do not permit it.
 */
static int
build_add(struct nvme_build *b, phys_bytes addr, size_t size)
{
	struct nvme_piece *last;

	if (b->count == 0) {
		if (addr & 0x3)
			return FALSE;	/* PRP entries are dword aligned */
	} else {
		last = &b->piece[b->count - 1];
		if ((last->addr + last->size) % NVME_PAGE != 0 ||
		    addr % NVME_PAGE != 0 || b->count == NVME_MAX_PIECES ||
		    b->bytes + size > max_transfer)
			return FALSE;
	}
	b->piece[b->count].addr = addr;
	b->piece[b->count].size = size;
	b->count++;
	b->bytes += size;
	return TRUE;
}

/*
 * Transfer the client buffers directly: map them, and put their pages in
 * commands. Return the number of bytes, or EAGAIN if the request needs the
 * bounce buffer.
 */
static ssize_t
transfer_direct(int do_write, u64_t lba, endpoint_t endpt,
	struct vumap_vir *vir, unsigned int vcount, size_t total)
{
	struct nvme_work *w = &work[blockdriver_mt_get_tid()];
	struct vumap_phys *phys = w->phys;
	struct nvme_build *build = &w->build;
	unsigned int vi;
	size_t voff, done, chunk;
	phys_bytes addr;
	int i, r, pcount;

	build->count = 0;
	build->bytes = 0;
	vi = 0;
	voff = 0;
	done = 0;

	/* Map as many segments as fit in 'phys', then the next ones. */
	while (vi < vcount) {
		pcount = NVME_MAX_PHYS;
		if ((r = sys_vumap(endpt, &vir[vi], vcount - vi, voff,
		    do_write ? VUA_READ : VUA_WRITE, phys, &pcount)) != OK)
			return r;

		for (i = 0; i < pcount; i++) {
			addr = phys[i].vp_addr;
			while (phys[i].vp_size > 0) {
				/* A piece ends at the end of its page. */
				chunk = MIN(phys[i].vp_size,
				    NVME_PAGE - addr % NVME_PAGE);
				if (!build_add(build, addr, chunk)) {
					if (build->count == 0 ||
					    build->bytes % lba_size != 0)
						return EAGAIN;
					if ((r = io_rw(do_write, lba,
					    build)) != OK)
						return r;
					lba += build->bytes / lba_size;
					done += build->bytes;
					build->count = 0;
					build->bytes = 0;
					if (!build_add(build, addr, chunk))
						return EAGAIN;
				}
				addr += chunk;
				phys[i].vp_size -= chunk;

				/* Move the position in the virtual vector. */
				voff += chunk;
				while (vi < vcount && voff >= vir[vi].vv_size) {
					voff -= vir[vi].vv_size;
					vi++;
				}
			}
		}
	}

	if (build->count > 0) {
		if (build->bytes % lba_size != 0)
			return EAGAIN;
		if ((r = io_rw(do_write, lba, build)) != OK)
			return r;
		done += build->bytes;
	}
	assert(done == total);
	return done;
}

/*
 * Copy between the client and the bounce buffer: 'size' bytes at offset
 * 'off' of the I/O vector.
 */
static int
bounce_copy(int to_client, endpoint_t endpt, iovec_s_t *iv,
	unsigned int count, size_t off, u8_t *buf, size_t size)
{
	unsigned int i;
	size_t chunk;
	int r;

	for (i = 0; i < count && size > 0; i++) {
		if (off >= iv[i].iov_size) {
			off -= iv[i].iov_size;
			continue;
		}
		chunk = MIN(iv[i].iov_size - off, size);
		if (endpt == SELF) {
			if (to_client)
				memcpy((u8_t *)iv[i].iov_addr + off, buf,
				    chunk);
			else
				memcpy(buf, (u8_t *)iv[i].iov_addr + off,
				    chunk);
		} else {
			if (to_client)
				r = sys_safecopyto(endpt, iv[i].iov_grant,
				    off, (vir_bytes)buf, chunk);
			else
				r = sys_safecopyfrom(endpt, iv[i].iov_grant,
				    off, (vir_bytes)buf, chunk);
			if (r != OK)
				return r;
		}
		buf += chunk;
		size -= chunk;
		off = 0;
	}
	return OK;
}

/*
 * Transfer through the bounce buffer of the thread, in whole blocks. For a
 * write that does not cover whole blocks, read the blocks first.
 */
static ssize_t
transfer_bounce(int do_write, u64_t position, endpoint_t endpt,
	iovec_s_t *iv, unsigned int count, size_t total)
{
	thread_id_t tid = blockdriver_mt_get_tid();
	u8_t *buf = bounce + tid * NVME_BOUNCE;
	phys_bytes buf_phys = bounce_phys + tid * NVME_BOUNCE;
	struct nvme_build *build = &work[tid].build;
	size_t done, head, size, span, chunk;
	u64_t lba;
	int r;

	/* The bytes of one command: a multiple of the block size. */
	chunk = MIN(max_transfer, NVME_BOUNCE);

	for (done = 0; done < total; done += size) {
		lba = (position + done) / lba_size;
		head = (position + done) % lba_size;
		size = MIN(total - done, chunk - head);
		span = roundup(head + size, lba_size);

		build->count = 0;
		build->bytes = 0;
		for (phys_bytes a = buf_phys; a < buf_phys + span;
		    a += NVME_PAGE)
			build_add(build, a, MIN(NVME_PAGE,
			    buf_phys + span - a));

		if (!do_write || head != 0 || span != size) {
			if ((r = io_rw(FALSE, lba, build)) != OK)
				return r;
		}
		if (do_write) {
			if ((r = bounce_copy(FALSE, endpt, iv, count, done,
			    buf + head, size)) != OK)
				return r;
			if ((r = io_rw(TRUE, lba, build)) != OK)
				return r;
		} else {
			if ((r = bounce_copy(TRUE, endpt, iv, count, done,
			    buf + head, size)) != OK)
				return r;
		}
	}
	return total;
}

static ssize_t
nvme_transfer(devminor_t minor, int do_write, u64_t position,
	endpoint_t endpt, iovec_t *iovec, unsigned int count, int UNUSED(flags))
{
	struct vumap_vir *vir = work[blockdriver_mt_get_tid()].vir;
	iovec_s_t *iv = (iovec_s_t *)iovec;
	struct device *dv;
	u64_t end;
	size_t total, size;
	unsigned int i;
	ssize_t r;

	if ((dv = nvme_part(minor)) == NULL)
		return ENXIO;
	if (count == 0 || count > NR_IOREQS)
		return EINVAL;

	/* The elements can have any size; the request is whole sectors. */
	total = 0;
	for (i = 0; i < count; i++) {
		size = iv[i].iov_size;
		if (size == 0 || size > LONG_MAX - total)
			return EINVAL;
		total += size;
	}
	if (position % NVME_SECTOR != 0 || total % NVME_SECTOR != 0)
		return EINVAL;

	/* Stop at the end of the partition. */
	if (position >= dv->dv_size)
		return 0;
	if (total > dv->dv_size - position)
		total = dv->dv_size - position;
	position += dv->dv_base;
	end = (u64_t)ns_blocks * lba_size;
	if (position >= end)
		return 0;
	total = MIN(total, end - position);

	/* The virtual vector, cut to the size of the transfer. */
	size = 0;
	for (i = 0; i < count && size < total; i++) {
		if (endpt == SELF)
			vir[i].vv_addr = iv[i].iov_addr;
		else
			vir[i].vv_grant = iv[i].iov_grant;
		vir[i].vv_size = MIN(iv[i].iov_size, total - size);
		size += vir[i].vv_size;
	}

	if (position % lba_size == 0 && total % lba_size == 0) {
		r = transfer_direct(do_write, position / lba_size, endpt, vir,
		    i, total);
		if (r != EAGAIN)
			return r;
	}
	return transfer_bounce(do_write, position, endpt, iv, i, total);
}

static int
nvme_open(devminor_t minor, int access)
{
	if (nvme_part(minor) == NULL)
		return ENXIO;

	if (open_count == 0) {
		memset(part, 0, sizeof(part));
		memset(subpart, 0, sizeof(subpart));
		part[0].dv_size = ns_blocks * lba_size;
		partition(&nvme_dtab, 0, P_PRIMARY, 0 /* ATAPI */);
		blockdriver_mt_set_workers(0, NVME_THREADS);
	}
	open_count++;
	return OK;
}

static int
nvme_close(devminor_t minor)
{
	if (nvme_part(minor) == NULL)
		return ENXIO;
	if (open_count == 0)
		return EINVAL;

	if (--open_count == 0) {
		(void)nvme_flush();
		blockdriver_mt_set_workers(0, 1);
		if (terminating)
			blockdriver_mt_terminate();
	}
	return OK;
}

static int
nvme_ioctl(devminor_t UNUSED(minor), unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, endpoint_t UNUSED(user_endpt))
{
	switch (request) {
	case DIOCOPENCT:
		return sys_safecopyto(endpt, grant, 0,
		    (vir_bytes)&open_count, sizeof(open_count));
	case DIOCFLUSH:
		return nvme_flush();
	}
	return ENOTTY;
}

static struct device *
nvme_part(devminor_t minor)
{
	if (minor >= 0 && minor < DEV_PER_DRIVE)
		return &part[minor];
	if (minor >= MINOR_d0p0s0 && minor < MINOR_d0p0s0 + SUB_PER_DRIVE)
		return &subpart[minor - MINOR_d0p0s0];
	return NULL;
}

static int
nvme_device(devminor_t minor, device_id_t *id)
{
	if (nvme_part(minor) == NULL)
		return ENXIO;
	*id = 0;
	return OK;
}

/*
 * Wake up the thread of each completed I/O command. Return the number of
 * completions.
 */
static unsigned int
complete_io(void)
{
	struct nvme_cqe cqe;
	unsigned int n = 0;

	while (queue_complete(&ioq, &cqe)) {
		n++;
		done_count++;
		if (cqe.cid >= NVME_THREADS) {
			dprintf(("completion with unknown identifier %u",
			    cqe.cid));
			continue;
		}
		if (pending > 0)
			pending--;
		done_status[cqe.cid] = NVME_CQE_STATUS(&cqe);
		blockdriver_mt_wakeup(cqe.cid);
	}
	if (n > 0)
		cq_doorbell(&ioq);
	return n;
}

/*
 * The interrupt: wake up the thread of each completed I/O command.
 */
static void
nvme_intr(unsigned int UNUSED(mask))
{
	complete_io();
	sys_irqenable(&irq_hook);
}

/*
 * The watchdog: each second while I/O commands are pending, look for
 * completions without an interrupt. Without it, a lost interrupt stops
 * the threads of the driver, and the file systems and VFS wait for them.
 * A completion is lost only if it was ready at the previous alarm also,
 * and the driver took no completion between the two alarms: a completion
 * that is ready at one alarm can have its interrupt on the way.
 */
static void
nvme_alarm(clock_t UNUSED(stamp))
{
	unsigned int n;
	int ready;

	alarm_set = FALSE;
	ready = queue_ready(&ioq);
	if (ready && watch_ready && done_count == watch_count) {
		n = complete_io();
		if (!lost_reported) {
			printf("nvme: %u completions without an interrupt "
			    "(IRQ %d%s)\n", n, irq, irq_msi ? ", MSI" : "");
			lost_reported = TRUE;
		}
		ready = FALSE;
	}
	watch_ready = ready;
	watch_count = done_count;
	if (pending > 0 && sys_setalarm(sys_hz(), FALSE) == OK)
		alarm_set = TRUE;
}

static int
sef_cb_init_fresh(int type, sef_init_info_t *UNUSED(info))
{
	long instance = 0, msi = 1;

	env_parse("instance", "d", 0, &instance, 0, 255);
	/* msi=0 keeps the INTx line, to examine it. */
	env_parse("msi", "d", 0, &msi, 0, 1);

	nvme_probe((int)instance, (int)msi);
	nvme_enable();
	nvme_identify();
	nvme_create_io_queues();

	blockdriver_announce(type);
	return OK;
}

static void
sef_cb_signal_handler(int signo)
{
	if (signo != SIGTERM)
		return;

	terminating = TRUE;
	if (open_count == 0) {
		nvme_shutdown();
		exit(0);
	}
}

int
main(int argc, char **argv)
{
	env_setargs(argc, argv);

	sef_setcb_init_fresh(sef_cb_init_fresh);
	sef_setcb_signal_handler(sef_cb_signal_handler);
	sef_startup();

	blockdriver_mt_task(&nvme_dtab);

	nvme_shutdown();
	return 0;
}
