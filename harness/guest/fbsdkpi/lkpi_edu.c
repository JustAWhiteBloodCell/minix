/*
 * A Linux PCI driver for the edu device of QEMU, on LinuxKPI (liblinuxkpi)
 * and the PCI bus of the FreeBSD driver shim (libfbsdkpi). lkpi_edu_main.c
 * runs it in a system service.
 *
 * The driver checks the Linux PCI interfaces: pci_register_driver() and
 * the probe of a device of the id table, pci_enable_device(),
 * pci_request_regions(), pci_iomap(), readl() and writel(),
 * request_irq() with completions and work from the interrupt handler,
 * synchronize_irq() (it returns when the handler has returned),
 * dma_set_mask_and_coherent() and dma_alloc_coherent() with the DMA engine
 * of the device, and the remove at pci_unregister_driver().
 *
 * MSI: the driver enables MSI with pci_enable_msi() (the edu device has
 * an MSI capability), checks the interrupts again with the MSI IRQ, and
 * goes back to the INTx line with pci_disable_msi(). With
 * lkpi_edu_keep_msi, the driver keeps MSI to its end and does not disable
 * it: the next driver of the device must get its INTx line (the shim
 * disables MSI when it adds a device, as Linux does). The shim had no
 * pci_alloc_msi(): i915, which uses MSI as on Linux, got no interrupts on
 * a NUC ("flip_done timed out"), because the INTx line of its GPU stays
 * quiet, as that of the I219 network controller.
 *
 * Resources: LinuxKPI finds the BARs and the IRQ line of a device in the
 * resource list of its struct pci_devinfo (the ivars of the device), and
 * reserves a BAR with pci_reserve_map(). The PCI bus of the shim had its
 * own ivars without a resource list, thus the attach of a Linux driver
 * read memory that was not a resource list.
 *
 * The program is Linux kernel code. Compile it with LINUXKPI_CC
 * (harness/mxh/suites.py).
 */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define EDU_VENDOR	0x1234
#define EDU_DEVICE	0x11e8

#define EDU_IDENT	0x00	/* 0xRRrr00ed: the version and 0xed */
#define EDU_LIVENESS	0x04	/* gives the inverse of the value written */
#define EDU_FACTORIAL	0x08	/* the value, then its factorial */
#define EDU_STATUS	0x20	/* bit 0: in progress; bit 7: IRQ at end */
#define EDU_STATUS_IRQ	0x80
#define EDU_IRQ_STATUS	0x24
#define EDU_IRQ_RAISE	0x60
#define EDU_IRQ_ACK	0x64
#define EDU_IRQ_FACT	0x01
#define EDU_IRQ_DMA	0x100
#define EDU_DMA_SRC	0x80
#define EDU_DMA_DST	0x88
#define EDU_DMA_COUNT	0x90
#define EDU_DMA_CMD	0x98
#define EDU_DMA_START	0x01
#define EDU_DMA_TO_RAM	0x02	/* from the device to the memory */
#define EDU_DMA_IRQ	0x04	/* raise EDU_IRQ_DMA at the end */
#define EDU_DMA_BUF	0x40000	/* the buffer of the device */
#define EDU_DMA_BITS	28
#define EDU_DMA_LEN	1024

#define EDU_IRQ_VALUE	0x5a5a0002

/* The results for lkpi_edu_main.c. */
int	lkpi_edu_failures;
int	lkpi_edu_probed;
int	lkpi_edu_removed;
int	lkpi_edu_interrupts;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	lkpi_edu_failures++;						\
} while (0)

struct edu {
	struct pci_dev		*pdev;
	void __iomem		*mmio;
	struct completion	irq_done;
	struct work_struct	work;
	struct completion	work_done;
	u32			irq_status;
	volatile int		in_handler;	/* the handler runs */
};

static void
edu_work(struct work_struct *w)
{
	struct edu *edu = container_of(w, struct edu, work);

	complete(&edu->work_done);
}

static irqreturn_t
edu_irq(int irq, void *arg)
{
	struct edu *edu = arg;
	u32 status;

	status = readl(edu->mmio + EDU_IRQ_STATUS);
	if (status == 0)
		return (IRQ_NONE);
	edu->in_handler = 1;
	writel(status, edu->mmio + EDU_IRQ_ACK);
	edu->irq_status = status;
	lkpi_edu_interrupts++;
	schedule_work(&edu->work);
	complete(&edu->irq_done);
	/* The waiter runs now: synchronize_irq() must wait for the end. */
	mdelay(20);
	edu->in_handler = 0;
	return (IRQ_HANDLED);
}

int lkpi_edu_keep_msi;

/* The interrupt mode of the checks, for the messages. */
static const char *edu_mode = "INTx";

/* Wait for an interrupt and for the work that its handler queues. */
static int
edu_wait(struct edu *edu, u32 bits, const char *what)
{

	if (wait_for_completion_timeout(&edu->irq_done,
	    msecs_to_jiffies(2000)) == 0) {
		FAIL("%s, %s: no interrupt\n", edu_mode, what);
		return (-ETIMEDOUT);
	}
	synchronize_irq(edu->pdev->irq);
	if (edu->in_handler)
		FAIL("%s: synchronize_irq returned while the handler runs\n",
		    what);
	if ((edu->irq_status & bits) != bits)
		FAIL("%s: interrupt status 0x%x, not 0x%x\n", what,
		    edu->irq_status, bits);
	if (wait_for_completion_timeout(&edu->work_done,
	    msecs_to_jiffies(2000)) == 0)
		FAIL("%s: the work of the interrupt did not run\n", what);
	return (0);
}

static void
edu_check_registers(struct edu *edu)
{
	u32 v;

	v = readl(edu->mmio + EDU_IDENT);
	if ((v & 0xff) != 0xed)
		FAIL("ident register 0x%x\n", v);
	writel(0x12345678, edu->mmio + EDU_LIVENESS);
	v = readl(edu->mmio + EDU_LIVENESS);
	if (v != ~0x12345678U)
		FAIL("liveness register 0x%x\n", v);
}

static void
edu_check_interrupts(struct edu *edu)
{
	u32 v;

	reinit_completion(&edu->irq_done);
	reinit_completion(&edu->work_done);
	writel(EDU_IRQ_VALUE, edu->mmio + EDU_IRQ_RAISE);
	if (edu_wait(edu, EDU_IRQ_VALUE, "raised interrupt") != 0)
		return;

	/* The factorial of 5, with an interrupt at the end. */
	reinit_completion(&edu->irq_done);
	reinit_completion(&edu->work_done);
	writel(EDU_STATUS_IRQ, edu->mmio + EDU_STATUS);
	writel(5, edu->mmio + EDU_FACTORIAL);
	if (edu_wait(edu, EDU_IRQ_FACT, "factorial") != 0)
		return;
	v = readl(edu->mmio + EDU_FACTORIAL);
	if (v != 120)
		FAIL("factorial of 5 is %u\n", v);
	writel(0, edu->mmio + EDU_STATUS);
}

/* The interrupts with MSI, then the INTx line again. */
static void
edu_check_msi(struct edu *edu)
{
	struct pci_dev *pdev = edu->pdev;
	unsigned int intx = pdev->irq;
	int error;

	free_irq(pdev->irq, edu);
	if ((error = pci_enable_msi(pdev)) != 0)
		FAIL("pci_enable_msi: %d\n", error);
	else if (!pdev->msi_enabled || pdev->irq == intx)
		FAIL("pci_enable_msi: IRQ %u, the INTx IRQ is %u\n", pdev->irq,
		    intx);
	else if ((error = request_irq(pdev->irq, edu_irq, 0, "lkpi_edu",
	    edu)) != 0)
		FAIL("request_irq of the MSI IRQ %u: %d\n", pdev->irq, error);
	else {
		edu_mode = "MSI";
		edu_check_interrupts(edu);
		if (lkpi_edu_keep_msi)
			return;
		edu_mode = "INTx after MSI";
		free_irq(pdev->irq, edu);
	}
	if (pdev->msi_enabled)
		pci_disable_msi(pdev);
	if (pdev->irq != intx)
		FAIL("pci_disable_msi: IRQ %u, not %u\n", pdev->irq, intx);
	if ((error = request_irq(pdev->irq, edu_irq, IRQF_SHARED, "lkpi_edu",
	    edu)) != 0)
		FAIL("request_irq %u after MSI: %d\n", pdev->irq, error);
	else
		edu_check_interrupts(edu);
}

/* Copy EDU_DMA_LEN bytes between 'addr' and the buffer of the device. */
static int
edu_dma(struct edu *edu, dma_addr_t addr, int to_ram)
{

	reinit_completion(&edu->irq_done);
	reinit_completion(&edu->work_done);
	writeq(to_ram ? EDU_DMA_BUF : addr, edu->mmio + EDU_DMA_SRC);
	writeq(to_ram ? addr : EDU_DMA_BUF, edu->mmio + EDU_DMA_DST);
	writeq(EDU_DMA_LEN, edu->mmio + EDU_DMA_COUNT);
	writeq(EDU_DMA_START | EDU_DMA_IRQ | (to_ram ? EDU_DMA_TO_RAM : 0),
	    edu->mmio + EDU_DMA_CMD);
	return (edu_wait(edu, EDU_IRQ_DMA, to_ram ? "DMA to memory" :
	    "DMA from memory"));
}

static void
edu_check_dma(struct edu *edu)
{
	struct device *dev = &edu->pdev->dev;
	dma_addr_t src_bus, dst_bus;
	u8 *src, *dst;
	int error, i;

	error = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(EDU_DMA_BITS));
	if (error != 0) {
		FAIL("dma_set_mask_and_coherent: %d\n", error);
		return;
	}
	src = dma_alloc_coherent(dev, EDU_DMA_LEN, &src_bus, GFP_KERNEL);
	dst = dma_alloc_coherent(dev, EDU_DMA_LEN, &dst_bus, GFP_KERNEL);
	if (src == NULL || dst == NULL) {
		FAIL("dma_alloc_coherent: NULL\n");
		goto out;
	}
	if (src_bus > DMA_BIT_MASK(EDU_DMA_BITS) ||
	    dst_bus > DMA_BIT_MASK(EDU_DMA_BITS))
		FAIL("dma_alloc_coherent: bus address above the mask\n");
	for (i = 0; i < EDU_DMA_LEN; i++) {
		src[i] = (u8)(i * 13 + 1);
		dst[i] = 0;
	}
	if (edu_dma(edu, src_bus, 0) != 0 || edu_dma(edu, dst_bus, 1) != 0)
		goto out;
	for (i = 0; i < EDU_DMA_LEN; i++)
		if (dst[i] != (u8)(i * 13 + 1)) {
			FAIL("DMA: byte %d is 0x%x, not 0x%x\n", i, dst[i],
			    (u8)(i * 13 + 1));
			break;
		}
out:
	if (src != NULL)
		dma_free_coherent(dev, EDU_DMA_LEN, src, src_bus);
	if (dst != NULL)
		dma_free_coherent(dev, EDU_DMA_LEN, dst, dst_bus);
}

/*
 * request_firmware() reads the image from /lib/firmware (the suite writes
 * EDU_FW there). Two requests of the same image share the data. A name
 * that is not there, and a name with "..", give an error.
 */
#define EDU_FW		"lkpi_edu/test-fw.bin"
#define EDU_FW_DATA	"lkpi_edu firmware 1\n"

static void
edu_check_firmware(struct pci_dev *pdev)
{
	const struct firmware *fw, *fw2;
	int error;

	if ((error = request_firmware(&fw, EDU_FW, &pdev->dev)) != 0) {
		FAIL("request_firmware %s: %d\n", EDU_FW, error);
		return;
	}
	if (fw->size != sizeof(EDU_FW_DATA) - 1 ||
	    memcmp(fw->data, EDU_FW_DATA, fw->size) != 0)
		FAIL("firmware %s: size %zu, wrong data\n", EDU_FW, fw->size);
	if ((error = request_firmware(&fw2, EDU_FW, &pdev->dev)) != 0)
		FAIL("second request_firmware: %d\n", error);
	else {
		if (fw2->data != fw->data)
			FAIL("two requests of the firmware have two copies\n");
		release_firmware(fw2);
	}
	release_firmware(fw);

	if ((error = firmware_request_nowarn(&fw, "lkpi_edu/none.bin",
	    &pdev->dev)) != -ENOENT) {
		FAIL("firmware that is not there: %d\n", error);
		if (error == 0)
			release_firmware(fw);
	}
	if ((error = firmware_request_nowarn(&fw,
	    "lkpi_edu/../lkpi_edu/test-fw.bin", &pdev->dev)) == 0) {
		FAIL("firmware name with \"..\" was read\n");
		release_firmware(fw);
	}
}

static int
edu_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct edu *edu;
	int error;

	lkpi_edu_probed++;
	if (pdev->vendor != EDU_VENDOR || pdev->device != EDU_DEVICE)
		FAIL("probe of device %04x:%04x\n", pdev->vendor,
		    pdev->device);
	edu = kzalloc(sizeof(*edu), GFP_KERNEL);
	if (edu == NULL)
		return (-ENOMEM);
	edu->pdev = pdev;
	init_completion(&edu->irq_done);
	init_completion(&edu->work_done);
	INIT_WORK(&edu->work, edu_work);
	pci_set_drvdata(pdev, edu);

	if ((error = pci_enable_device(pdev)) != 0) {
		FAIL("pci_enable_device: %d\n", error);
		goto fail;
	}
	pci_set_master(pdev);
	if ((error = pci_request_regions(pdev, "lkpi_edu")) != 0) {
		FAIL("pci_request_regions: %d\n", error);
		goto fail_disable;
	}
	if (pci_resource_len(pdev, 0) < 0x1000)
		FAIL("BAR 0: length %lu\n",
		    (unsigned long)pci_resource_len(pdev, 0));
	edu->mmio = pci_iomap(pdev, 0, 0);
	if (edu->mmio == NULL) {
		FAIL("pci_iomap: NULL\n");
		error = -ENOMEM;
		goto fail_release;
	}
	if (pdev->irq == 0 || pdev->irq == LINUX_IRQ_INVALID) {
		FAIL("no IRQ (pdev->irq %u)\n", pdev->irq);
		error = -ENXIO;
		goto fail_unmap;
	}
	if ((error = request_irq(pdev->irq, edu_irq, IRQF_SHARED, "lkpi_edu",
	    edu)) != 0) {
		FAIL("request_irq %u: %d\n", pdev->irq, error);
		goto fail_unmap;
	}

	edu_check_registers(edu);
	edu_check_interrupts(edu);
	edu_check_msi(edu);
	edu_check_dma(edu);
	edu_check_firmware(pdev);
	return (0);

fail_unmap:
	pci_iounmap(pdev, edu->mmio);
fail_release:
	pci_release_regions(pdev);
fail_disable:
	pci_disable_device(pdev);
fail:
	kfree(edu);
	return (error);
}

static void
edu_remove(struct pci_dev *pdev)
{
	struct edu *edu = pci_get_drvdata(pdev);

	lkpi_edu_removed++;
	free_irq(pdev->irq, edu);
	flush_work(&edu->work);
	pci_iounmap(pdev, edu->mmio);
	pci_release_regions(pdev);
	pci_disable_device(pdev);
	kfree(edu);
}

static const struct pci_device_id edu_ids[] = {
	{ PCI_DEVICE(EDU_VENDOR, EDU_DEVICE) },
	{ 0 }
};

static struct pci_driver edu_driver = {
	.name = "lkpi_edu",
	.id_table = edu_ids,
	.probe = edu_probe,
	.remove = edu_remove,
};

static int __init
edu_init(void)
{
	int error;

	error = pci_register_driver(&edu_driver);
	if (error != 0)
		FAIL("pci_register_driver: %d\n", error);
	return (error);
}
module_init(edu_init);

/* Unregister the driver: the remove of each device runs. */
void lkpi_edu_exit(void);

void
lkpi_edu_exit(void)
{

	pci_unregister_driver(&edu_driver);
}
