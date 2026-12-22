/*
 * libfbsdkpi: the user memory of copyin(9), copyout(9) and uiomove(9).
 *
 * A server that gets the data of a request with a grant sets this function
 * before the first request. It copies 'len' bytes between 'kaddr' and the
 * user address 'uaddr', to the user if 'to' is not 0, and gives 0 or an error
 * number. The server decides what a user address is, for example an offset
 * in the grant. Without the function, a user address is an address of the
 * process. A request of the character driver (cdev.c) has its own function.
 */
#ifndef _FBSDKPI_COPY_H_
#define _FBSDKPI_COPY_H_

extern int (*fbsdkpi_user_copy)(const void *uaddr, void *kaddr,
	    unsigned long len, int to);

#endif /* !_FBSDKPI_COPY_H_ */
