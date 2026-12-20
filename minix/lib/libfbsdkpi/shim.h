/*
 * The functions that the files of the FreeBSD part of the shim use from
 * each other. They are not FreeBSD functions.
 */
#ifndef _FBSDKPI_SHIM_H_
#define _FBSDKPI_SHIM_H_

struct thread;

/* proc.c: a new struct thread joins proc0; its POSIX thread ends. */
void	fbsdkpi_thread_link(struct thread *td);
void	fbsdkpi_thread_unlink(struct thread *td);

/* clock.c: start the clock thread (fbsdkpi_init()). */
void	fbsdkpi_clock_start(void);

/* sleepq.c: end the interruptible sleeps of td with EINTR, until
 * fbsdkpi_thread_uninterrupt().
 */
void	fbsdkpi_thread_interrupt(struct thread *td);
void	fbsdkpi_thread_uninterrupt(struct thread *td);

/*
 * cdev.c: copyin(9) and copyout(9) for a request of the character driver.
 * Give 0 if the thread runs no request. Else copy, set *error and give 1.
 */
int	fbsdkpi_cdev_copy(const void *uaddr, void *kaddr, unsigned long len,
	    int to, int *error);

/*
 * cdev.c: give the memory object and the offset of the mmap request of
 * the thread (vm_mmap_object()). Give ENODEV if the thread runs no mmap
 * request.
 */
int	fbsdkpi_cdev_mmap_result(int memobj, unsigned long long offset);
/*
 * cdev.c: map memory object 'memobj' into the user process of the request
 * that the thread runs (vm_map_find()). Give ENODEV if the thread runs no
 * request of a user process.
 */
int	fbsdkpi_cdev_user_map(int memobj, unsigned long long offset,
	    unsigned long len, int prot, unsigned long *addr);
/*
 * The requests of VM to the pager (vmpage.c): give the page at 'offset' of
 * memory object 'memobj' from its VM object, and drop the reference of the
 * VM object when the memory object has no mappings.
 */
void	fbsdkpi_page_fault(int memobj, unsigned long long offset, int write);
void	fbsdkpi_page_unmapped(int memobj);

/*
 * vmpage.c: the pager of d_mmap(9) for vm_pager_allocate(OBJT_DEVICE), and
 * the function that releases the list of an OBJT_SG object (pager.c sets
 * it).
 */
struct cdev_pager_ops;
struct vm_object;
extern const struct cdev_pager_ops fbsdkpi_old_dev_pager_ops;
extern void (*fbsdkpi_sg_pager_dealloc)(struct vm_object *);

#endif /* !_FBSDKPI_SHIM_H_ */
