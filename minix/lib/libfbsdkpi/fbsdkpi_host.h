/*
 * The interface between the two parts of libfbsdkpi.
 *
 * The FreeBSD part is compiled with the FreeBSD kernel headers. The host
 * part is compiled with the headers of MINIX-CS and uses libc and POSIX
 * threads. The two sets of headers do not agree on many types, thus this
 * interface uses only the basic C types.
 */
#ifndef _FBSDKPI_HOST_H_
#define _FBSDKPI_HOST_H_

/*
 * Kernel memory (host_mem.c): wired memory. A block of at most one page is
 * in one page. fbsdkpi_host_alloc_contig() gives physically contiguous
 * memory at or below the physical address 'high', or NULL.
 * fbsdkpi_host_alloc_size() gives the usable size of a block, or 0 for
 * memory that is not kernel memory.
 */
void	*fbsdkpi_host_alloc(unsigned long size, int zero);
void	*fbsdkpi_host_alloc_contig(unsigned long size, unsigned long long high,
	    unsigned long align, unsigned long long boundary);
unsigned long fbsdkpi_host_alloc_size(void *ptr);
void	 fbsdkpi_host_free(void *ptr);
/*
 * Physically contiguous pages at or below the physical address 'high',
 * aligned to 64 KB if 'align64k' is not 0, mapped into the process: the
 * mapping keeps them. A system service sets this function (host_page.c);
 * it can use any limit. Without it, fbsdkpi_host_alloc_contig() uses the
 * limits of mmap(2): 1 MB, 16 MB and 4 GB.
 */
extern void *(*fbsdkpi_host_contig_pages)(unsigned long size,
	    unsigned long long high, int align64k);

/*
 * Read all of the regular file 'path' into new memory (fbsdkpi_host_free()).
 * Give 0, or an error number of MINIX-CS as a positive value.
 */
int	 fbsdkpi_host_read_file(const char *path, void **data,
	    unsigned long *size);

/*
 * Console output and the end of the process. The console output goes to
 * fbsdkpi_host_log if it is set (fbsdkpi_log_kernel()), else to standard
 * error.
 */
extern void (*fbsdkpi_host_log)(const char *buf, unsigned long len);
void	 fbsdkpi_host_write(const char *buf, unsigned long len);
void	 fbsdkpi_host_abort(void) __attribute__((__noreturn__));

/* A pointer for each thread: the FreeBSD part keeps its struct thread
 * there.
 */
void	*fbsdkpi_host_get_self(void);
void	 fbsdkpi_host_set_self(void *ptr);

/* Threads: a new detached thread runs func(arg); 0 or an error number. */
int	 fbsdkpi_host_thread_create(void (*func)(void *), void *arg);
/* The lock of the virtual CPU (critical sections). */
void	 fbsdkpi_host_cpu_lock(void);
void	 fbsdkpi_host_cpu_unlock(void);
/* Give the CPU to another thread that can run. */
void	 fbsdkpi_host_yield(void);
void	 fbsdkpi_host_thread_exit(void) __attribute__((__noreturn__));

/* The time since the start of the process, in nanoseconds. */
long long fbsdkpi_host_uptime_ns(void);

/* The time of day (UTC), in nanoseconds since the epoch. */
long long fbsdkpi_host_realtime_ns(void);
/* Stop the calling thread for at least 'ns' nanoseconds. */
void	 fbsdkpi_host_sleep_ns(long long ns);

/*
 * Wait queues. A wait queue is a hash table of buckets with a mutex and a
 * condition variable. A channel is an address that selects a bucket.
 * A thread locks the bucket of a channel, examines the state that the
 * channel stands for, and waits; a different thread changes the state,
 * and wakes up the channel with the bucket locked. A wakeup wakes up all
 * the threads of the bucket, thus a thread must examine the state again
 * after it wakes up.
 *
 * There is one table for the contention of the mutexes and one table for
 * sleep(9), thus a thread can release a mutex while it holds the bucket
 * of a sleep channel.
 */
#define FBSDKPI_WQ_LOCK		0	/* contention of mutexes */
#define FBSDKPI_WQ_SLEEP	1	/* sleep(9) and wakeup(9) */

void	 fbsdkpi_host_wq_lock(int table, const volatile void *chan);
void	 fbsdkpi_host_wq_unlock(int table, const volatile void *chan);
/* Wait with the bucket locked; ns <= 0: no time limit. Gives 1 at the
 * time limit, else 0.
 */
int	 fbsdkpi_host_wq_wait(int table, const volatile void *chan,
	    long long ns);
void	 fbsdkpi_host_wq_wake(int table, const volatile void *chan);

/*
 * Devices (host_pci.c). A program that uses these functions is a system
 * service. 'devind' is the index of a device in the PCI server. The
 * functions give 0 or an error number, unless the comment tells otherwise.
 */
/* The first and next PCI device of the service: 1 if there is one. */
int	 fbsdkpi_host_pci_first(int *devind, unsigned int *vid,
	    unsigned int *did);
int	 fbsdkpi_host_pci_next(int *devind, unsigned int *vid,
	    unsigned int *did);
/* The device at a bus, slot and function, if the service may use it. */
int	 fbsdkpi_host_pci_find(int bus, int slot, int func, int *devind);
int	 fbsdkpi_host_pci_reserve(int devind);
/* The bus, slot (device) and function numbers of a device. */
int	 fbsdkpi_host_pci_slot(int devind, int *bus, int *slot, int *func);
/* Configuration space; 'width' is 1, 2 or 4 bytes. */
unsigned int fbsdkpi_host_pci_read(int devind, int reg, int width);
void	 fbsdkpi_host_pci_write(int devind, int reg, unsigned int val,
	    int width);
/* MSI: the number of messages of the device (0 or 1); enable one
 * message and give its IRQ; disable it (the INTx line comes back).
 */
int	 fbsdkpi_host_pci_msi_count(int devind);
int	 fbsdkpi_host_pci_msi_enable(int devind, int *irq);
void	 fbsdkpi_host_pci_msi_disable(int devind, int irq);
/* Disable the MSI that a driver before this one left enabled: the kernel
 * released its IRQ at the exit of that driver.
 */
void	 fbsdkpi_host_pci_msi_reset(int devind);
/* The base, size and type (I/O ports or memory) of the BAR at 'reg'. */
int	 fbsdkpi_host_pci_bar(int devind, int reg, unsigned long long *base,
	    unsigned long long *size, int *io);
/* Map physical memory into the process: NULL on failure. The cache mode
 * is FBSDKPI_CACHE_* (fbsdkpi_host_map_phys(): write-back, thus the MTRR
 * of the firmware decide).
 */
void	*fbsdkpi_host_map_phys(unsigned long long base, unsigned long size);
void	*fbsdkpi_host_map_phys_cache(unsigned long long base,
	    unsigned long size, int cache);
void	 fbsdkpi_host_unmap_phys(void *va, unsigned long size);
/* The endpoint of the calling thread, and a notification to a thread. */
int	 fbsdkpi_host_self(void);
/* The number of pages of physical memory of the system. */
unsigned long fbsdkpi_host_phys_pages(void);
/* The process ID of the process. */
int	 fbsdkpi_host_getpid(void);
int	 fbsdkpi_host_notify(int ep);
/*
 * Interrupts. The thread that calls fbsdkpi_host_irq_attach() gets the
 * notifications of the IRQ line. fbsdkpi_host_irq_wait() gives 1 for an
 * interrupt and 0 for a notification from another thread of the process.
 * After an interrupt, the line stays disabled until
 * fbsdkpi_host_irq_enable().
 */
int	 fbsdkpi_host_irq_attach(int irq, int *hook);
int	 fbsdkpi_host_irq_wait(void);
void	 fbsdkpi_host_irq_enable(int hook);
void	 fbsdkpi_host_irq_detach(int hook);
/*
 * DMA. fbsdkpi_host_dma_alloc() gives physically contiguous memory at
 * a physical address aligned to 'align', and below 'lowaddr' if it can,
 * or NULL. fbsdkpi_host_vtophys() gives the physical address of 'len'
 * bytes at 'va' that are in one page.
 */
void	*fbsdkpi_host_dma_alloc(unsigned long size, unsigned long long lowaddr,
	    unsigned long align, unsigned long long *pa);
void	 fbsdkpi_host_dma_free(void *va, unsigned long size);
int	 fbsdkpi_host_vtophys(void *va, unsigned long len,
	    unsigned long long *pa);

/*
 * Character devices (host_cdev.c and cdev.c). The host part receives the
 * requests of VFS, and the FreeBSD part runs them. The minor of a request
 * is the minor of a device (make_dev(9)) for an open, else the minor of
 * an open file (a clone device). A worker thread of the FreeBSD part runs
 * each open, close, read, write and ioctl, and then calls the 'done'
 * function of the host part. 'result' is a count of bytes, the minor of the
 * new open file for an open, or -E for a FreeBSD error E.
 */
#define FBSDKPI_CDEV_OPEN	1
#define FBSDKPI_CDEV_CLOSE	2
#define FBSDKPI_CDEV_READ	3
#define FBSDKPI_CDEV_WRITE	4
#define FBSDKPI_CDEV_IOCTL	5
#define FBSDKPI_CDEV_MMAP	6	/* 'result' is 0, and memobj */
/*
 * The requests of VM to the pager of a memory object (vm_memobj_pager()):
 * 'minor' is the object, 'pos' the offset, 'flags' FBSDKPI_CDEV_FWRITE for
 * a write. They have no reply to VFS: the worker tells VM.
 */
#define FBSDKPI_CDEV_VMFAULT	7	/* a page of the object */
#define FBSDKPI_CDEV_VMUNMAP	8	/* the object has no mappings */
/* TTY drew on the frame buffer of the consoles (fbsdkpi_tty_drawn). */
#define FBSDKPI_CDEV_TTYDRAW	9

/* 'flags' of a request. */
#define FBSDKPI_CDEV_FREAD	0x01	/* open: for read */
#define FBSDKPI_CDEV_FWRITE	0x02	/* open: for write */
#define FBSDKPI_CDEV_NONBLOCK	0x04	/* read, write, ioctl: do not wait */
#define FBSDKPI_CDEV_IN		0x08	/* ioctl: copy the data in */
#define FBSDKPI_CDEV_OUT	0x10	/* ioctl: copy the data out */

/* Select operations: the bits of CDEV_OP_RD, CDEV_OP_WR, CDEV_OP_ERR. */
#define FBSDKPI_CDEV_OP_RD	0x01
#define FBSDKPI_CDEV_OP_WR	0x02
#define FBSDKPI_CDEV_OP_ERR	0x04

struct fbsdkpi_cdev_req {
	struct fbsdkpi_cdev_req *next;	/* on a queue */
	int		 type;		/* FBSDKPI_CDEV_OPEN, ... */
	int		 minor;
	int		 flags;
	int		 endpt;		/* VFS: the grant is from it */
	int		 user;		/* the user process */
	unsigned int	 id;		/* the ID of the request of VFS */
	int		 grant;		/* the data of read, write, ioctl */
	unsigned long	 size;		/* the size of the data */
	unsigned long long pos;		/* read and write: the position */
	unsigned long	 cmd;		/* ioctl: the command */
	long		 result;
	int		 memobj;	/* mmap: the memory object */
	unsigned long long memobj_offset; /* mmap: the offset in it */
	void		*td;		/* FreeBSD part: the worker */
};

/*
 * The functions of the host part for the FreeBSD part. The host part gives
 * them with fbsdkpi_cdev_init() before the first request, thus a program
 * that does not run the character driver does not link them (libsys,
 * libchardriver).
 */
struct fbsdkpi_cdev_host {
	/* The result of a request is ready (any thread). */
	void	(*done)(struct fbsdkpi_cdev_req *req);
	/* The select state of an open file can be changed (any thread). */
	void	(*selwake)(int minor);
	/*
	 * Copy to (to != 0) or from the memory of a grant at offset 'off',
	 * or the memory of a user process at address 'addr'. Give 0 or
	 * EFAULT.
	 */
	int	(*copy_grant)(int endpt, int grant, unsigned long off,
		    void *buf, unsigned long len, int to);
	int	(*copy_user)(int user, unsigned long addr, void *buf,
		    unsigned long len, int to);
	/*
	 * mmap: give a hold on memory object 'memobj' to process 'user' for
	 * its mapping (vm_memobj_give(3)). Give 0 or an error.
	 */
	int	(*mmap_give)(int memobj, int user);
	/*
	 * Map 'len' bytes of memory object 'memobj' from offset 'off' into
	 * process 'user' (a shared mapping with the PROT_* bits 'prot').
	 * Give 0 and the address, or an error.
	 */
	int	(*user_map)(int memobj, int user, unsigned long long off,
		    unsigned long len, int prot, unsigned long *addr);
	/*
	 * The files of the device in process 'user' (copyfd(2)): make a file
	 * of the minor and give its descriptor ('size' is the size of the
	 * file for lseek(2) with SEEK_END); give the minor of the file 'fd';
	 * close the file 'fd'. Give the result or -error.
	 */
	int	(*newfd)(int user, int minor, int cloexec, off_t size);
	int	(*fdminor)(int user, int fd);
	int	(*closefd)(int user, int fd);
	/*
	 * A thread of the receive pool of the service: wait for the next
	 * request that the thread can run itself, and give it. The thread
	 * gives other messages to the leader. See fbsdkpi_cdev_pool_start().
	 */
	struct fbsdkpi_cdev_req *(*pool_next)(void);
	/*
	 * The set of devices or aliases changed (any thread): the host part
	 * gives the new list (fbsdkpi_cdev_nodes()) to devfs.
	 */
	void	(*nodes_changed)(void);
};

/*
 * Pages (host_page.c and vmpage.c). The FreeBSD part keeps its pages
 * (vm_page) in chunks. Each chunk is a memory object of VM that the
 * process maps, thus the pages can go to the mmap(2) of a device. A
 * system service gives the functions of the host part with
 * fbsdkpi_page_init() (host_pci.c and host_cdev.c do this). Other
 * programs get chunks of anonymous memory without physical addresses, and
 * no memory objects.
 */
#define FBSDKPI_PAGE_CONTIG	0x01	/* physically contiguous */
#define FBSDKPI_PAGE_LOWER4G	0x02	/* below 4 GB */

struct fbsdkpi_page_host {
	/*
	 * Make a chunk of 'npages' clear pages: its memory object, its
	 * address in the process and the physical address of each page.
	 */
	int	(*chunk_alloc)(unsigned long npages, int flags, int *obj,
		    void **va, unsigned long long *pa);
	/*
	 * Put a new, clear page at page 'index' of a chunk: processes that
	 * map the old page keep it. Give the physical address of the new page.
	 */
	int	(*chunk_renew)(int obj, void *va, unsigned long index,
		    unsigned long long *pa);
	/* Memory objects for mmap(2) (see vm_memobj_create(3)). */
	int	(*obj_create)(unsigned long long size, int *obj);
	int	(*obj_resize)(int obj, unsigned long long size);
	int	(*obj_link)(int obj, unsigned long long off, int src,
		    unsigned long long src_off, unsigned long len);
	int	(*obj_setphys)(int obj, unsigned long long off,
		    unsigned long long pa, unsigned long len);
	void	(*obj_release)(int obj);
	/* The pager of an object (VM_MEMOBJ_FAULT requests). */
	int	(*obj_pager)(int obj);
	/* Remove pages from the object and from its mappings. */
	int	(*obj_revoke)(int obj, unsigned long long off, unsigned long len);
	/* The end of a fault request: 'error' 0 if the object has the page. */
	int	(*obj_faulted)(int obj, unsigned long long off, int error);
	/* The mappings of the object, with the holds for the next mmap. */
	int	(*obj_maps)(int obj, int *maps);
	/* The cache mode of the mappings (FBSDKPI_CACHE_*). */
	int	(*obj_cache)(int obj, int mode);
	/* Map device memory into the process with a cache mode: NULL on
	 * failure. 'base' and 'size' are page aligned.
	 */
	void	*(*phys_map)(unsigned long long base, unsigned long size,
		    int cache);
	void	(*phys_unmap)(void *va, unsigned long size);
	/* Reserve 'size' bytes of address space with no access: at 'va' if
	 * it is not NULL (the mapping that is there goes). NULL on failure.
	 */
	void	*(*kva_reserve)(void *va, unsigned long size);
	/* Map 'size' bytes of an object (from offset 0) at 'va' for read and
	 * write, in place of the mapping that is there.
	 */
	int	(*obj_map_at)(int obj, void *va, unsigned long size);
	/* Remove the mappings of an address range. */
	void	(*kva_release)(void *va, unsigned long size);
	/* The number of free pages of RAM. */
	unsigned long (*free_pages)(void);
};

/* The cache modes of the mappings of a memory object (obj_cache). */
#define	FBSDKPI_CACHE_WB	0	/* write-back */
#define	FBSDKPI_CACHE_WC	1	/* write-combining */
#define	FBSDKPI_CACHE_UC	2	/* uncached */

/* FreeBSD part: use the page functions of a system service. */
void	 fbsdkpi_page_init(const struct fbsdkpi_page_host *host);
/* The page functions of a system service (host_page.c). */
extern const struct fbsdkpi_page_host fbsdkpi_service_pages;
/* Use the page functions of the system service. */
void	 fbsdkpi_service_pages_init(void);
/* The chunks of other programs (host_mem.c). */
void	*fbsdkpi_host_anon_chunk(unsigned long npages, int flags);

/* FreeBSD part: start the character driver with the host functions. */
void	 fbsdkpi_cdev_init(const struct fbsdkpi_cdev_host *host);
/*
 * FreeBSD part: write the list of the devices and aliases into 'buf', one
 * line for each, and give the length of the full list (as snprintf(3)):
 *   "c MINOR MODE UID GID NAME"	a device (MODE in octal)
 *   "a NAME DEVICE"			an alias of the device DEVICE
 * Give the generation of the list in 'gen': it changes at each change.
 */
int	 fbsdkpi_cdev_nodes(char *buf, size_t len, unsigned int *gen);
/* FreeBSD part: queue a request for a worker. */
void	 fbsdkpi_cdev_start(struct fbsdkpi_cdev_req *req);
/*
 * Start 'n' workers that receive the requests of VFS themselves through the
 * receive pool of the service (docs/service-threads.md): the host function
 * pool_next() gives each request, and done() replies. Give the number of
 * workers that started.
 */
int	 fbsdkpi_cdev_pool_start(int n);
/* FreeBSD part: end the request. Give 1 if no worker had started it (then
 * there is no call of the done function), else interrupt the
 * interruptible sleeps of the worker and give 0.
 */
int	 fbsdkpi_cdev_cancel(struct fbsdkpi_cdev_req *req);
/* FreeBSD part: the select operations of 'ops' that are ready on an open
 * file. If 'record' is not 0 and the result is 0, the driver calls the
 * 'selwake' function of the host part when the state of the file changes.
 */
int	 fbsdkpi_cdev_poll(int minor, int ops, int record);

#endif /* !_FBSDKPI_HOST_H_ */
