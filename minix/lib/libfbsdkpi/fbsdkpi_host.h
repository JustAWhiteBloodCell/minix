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

/* Console output (standard error) and the end of the process. */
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
int	 fbsdkpi_host_pci_reserve(int devind);
/* The bus, slot (device) and function numbers of a device. */
int	 fbsdkpi_host_pci_slot(int devind, int *bus, int *slot, int *func);
/* Configuration space; 'width' is 1, 2 or 4 bytes. */
unsigned int fbsdkpi_host_pci_read(int devind, int reg, int width);
void	 fbsdkpi_host_pci_write(int devind, int reg, unsigned int val,
	    int width);
/* The base, size and type (I/O ports or memory) of the BAR at 'reg'. */
int	 fbsdkpi_host_pci_bar(int devind, int reg, unsigned long long *base,
	    unsigned long long *size, int *io);
/* Map physical memory into the process: NULL on failure. */
void	*fbsdkpi_host_map_phys(unsigned long long base, unsigned long size);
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

#endif /* !_FBSDKPI_HOST_H_ */
