/* The functions between the parts of libnbkpi. */
#ifndef _NBKPI_INT_H_
#define _NBKPI_INT_H_

/* thread.c */
void	nbkpi_main(const struct chardriver *) __dead;
void	nbkpi_defer(void (*)(void));
lwp_t	*nbkpi_request_lwp(endpoint_t, cdev_id_t);

/* pci.c */
void	nbkpi_pci_intr(void);

#endif /* !_NBKPI_INT_H_ */
