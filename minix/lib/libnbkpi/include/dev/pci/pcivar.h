/*
 * The NetBSD kernel header <dev/pci/pcivar.h> for MINIX-CS driver
 * processes: PCI functions on the PCI server (libsys pci_*).
 */
#ifndef _NBKPI_PCIVAR_H_
#define _NBKPI_PCIVAR_H_

#include <nbkpi.h>

typedef uint32_t pcireg_t;

#include <dev/pci/pcireg.h>

typedef void *pci_chipset_tag_t;	/* not used */
typedef int pcitag_t;			/* the devind of libsys */
typedef int pci_intr_handle_t;		/* the IRQ line */

/* The arguments of the attachment of a PCI driver. */
struct pci_attach_args {
	pci_chipset_tag_t pa_pc;
	pcitag_t	pa_tag;
	pcireg_t	pa_id;
	pcireg_t	pa_class;
	bus_dma_tag_t	pa_dmat;
	bus_dma_tag_t	pa_dmat64;
	int		pa_bus, pa_device, pa_function;
};

#define PCI_COMPAT_EOL		DEVICE_COMPAT_EOL

/* The driver of the root device "pci0". */
extern struct cfdriver pci_cd;

pcireg_t pci_conf_read(pci_chipset_tag_t, pcitag_t, int);
void	pci_conf_write(pci_chipset_tag_t, pcitag_t, int, pcireg_t);
pcireg_t pci_mapreg_type(pci_chipset_tag_t, pcitag_t, int);
int	pci_mapreg_map(const struct pci_attach_args *, int, pcireg_t, int,
	    bus_space_tag_t *, bus_space_handle_t *, bus_addr_t *,
	    bus_size_t *);
const struct device_compatible_entry *pci_compatible_lookup(
	    const struct pci_attach_args *,
	    const struct device_compatible_entry *);
int	pci_compatible_match(const struct pci_attach_args *,
	    const struct device_compatible_entry *);
#define pci_dma64_available(pa)	((void)(pa), true)

int	pci_intr_alloc(const struct pci_attach_args *, pci_intr_handle_t **,
	    int *, int);
void	pci_intr_release(pci_chipset_tag_t, pci_intr_handle_t *, int);
const char *pci_intr_string(pci_chipset_tag_t, pci_intr_handle_t, char *,
	    size_t);
void	*pci_intr_establish_xname(pci_chipset_tag_t, pci_intr_handle_t, int,
	    int (*)(void *), void *, const char *);
void	pci_intr_disestablish(pci_chipset_tag_t, void *);

/* Run the established interrupt handlers; the main loop calls this. */
void	nbkpi_pci_intr(void);

/* Attach the driver of a PCI function under the root device "pci0". */
device_t nbkpi_pci_attach(int devind);

#endif /* !_NBKPI_PCIVAR_H_ */
