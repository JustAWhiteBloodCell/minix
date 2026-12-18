/*
 * NVM Express: the registers of the controller and the structures of the
 * queues and commands that the nvme driver uses (NVM Express Base
 * Specification, revision 1.4).
 */
#ifndef _NVME_H
#define _NVME_H

/* Controller registers (offsets in BAR 0). */
#define NVME_REG_CAP		0x00	/* capabilities (64 bits) */
#define NVME_REG_VS		0x08	/* version */
#define NVME_REG_INTMS		0x0c	/* interrupt mask set */
#define NVME_REG_INTMC		0x10	/* interrupt mask clear */
#define NVME_REG_CC		0x14	/* controller configuration */
#define NVME_REG_CSTS		0x1c	/* controller status */
#define NVME_REG_AQA		0x24	/* admin queue attributes */
#define NVME_REG_ASQ		0x28	/* admin submission queue (64 bits) */
#define NVME_REG_ACQ		0x30	/* admin completion queue (64 bits) */
#define NVME_REG_DBS		0x1000	/* first doorbell */

/* Fields of CAP. */
#define NVME_CAP_MQES(cap)	((unsigned int)((cap) & 0xffff))
#define NVME_CAP_TO(cap)	((unsigned int)(((cap) >> 24) & 0xff))
#define NVME_CAP_DSTRD(cap)	((unsigned int)(((cap) >> 32) & 0xf))
#define NVME_CAP_CSS_NVM(cap)	(((cap) >> 37) & 0x1)
#define NVME_CAP_MPSMIN(cap)	((unsigned int)(((cap) >> 48) & 0xf))

/* Fields of CC. */
#define NVME_CC_EN		0x00000001
#define NVME_CC_CSS_NVM		0x00000000
#define NVME_CC_MPS(n)		((n) << 7)	/* page size 2^(12+n) */
#define NVME_CC_AMS_RR		0x00000000
#define NVME_CC_SHN_NORMAL	0x00004000
#define NVME_CC_SHN_MASK	0x0000c000
#define NVME_CC_IOSQES(n)	((n) << 16)	/* entry size 2^n */
#define NVME_CC_IOCQES(n)	((n) << 20)

/* Fields of CSTS. */
#define NVME_CSTS_RDY		0x00000001
#define NVME_CSTS_CFS		0x00000002	/* fatal status */
#define NVME_CSTS_SHST_MASK	0x0000000c
#define NVME_CSTS_SHST_DONE	0x00000008

/* Admin command opcodes. */
#define NVME_ADM_DELETE_SQ	0x00
#define NVME_ADM_CREATE_SQ	0x01
#define NVME_ADM_DELETE_CQ	0x04
#define NVME_ADM_CREATE_CQ	0x05
#define NVME_ADM_IDENTIFY	0x06

/* NVM command opcodes. */
#define NVME_CMD_FLUSH		0x00
#define NVME_CMD_WRITE		0x01
#define NVME_CMD_READ		0x02

/* Values of CNS for the identify command. */
#define NVME_CNS_NAMESPACE	0x00
#define NVME_CNS_CONTROLLER	0x01

/* Flags of the create queue commands (command dword 11). */
#define NVME_QUEUE_PC		0x0001		/* physically contiguous */
#define NVME_QUEUE_IEN		0x0002		/* interrupts enabled */

/* A submission queue entry (64 bytes). */
struct nvme_sqe {
	u8_t opcode;
	u8_t flags;
	u16_t cid;		/* command identifier */
	u32_t nsid;		/* namespace identifier */
	u32_t cdw2;
	u32_t cdw3;
	u64_t mptr;		/* metadata pointer */
	u64_t prp1;		/* first data page */
	u64_t prp2;		/* second data page, or the PRP list */
	u32_t cdw10;
	u32_t cdw11;
	u32_t cdw12;
	u32_t cdw13;
	u32_t cdw14;
	u32_t cdw15;
};

/* A completion queue entry (16 bytes). */
struct nvme_cqe {
	u32_t result;		/* command specific */
	u32_t rsvd;
	u16_t sqhd;		/* head of the submission queue */
	u16_t sqid;		/* submission queue identifier */
	u16_t cid;		/* command identifier */
	u16_t status;		/* bit 0: phase tag; bits 1-15: status */
};

#define NVME_CQE_PHASE(cqe)	((cqe)->status & 0x1)
#define NVME_CQE_STATUS(cqe)	((cqe)->status >> 1)	/* 0: success */

/* Offsets in the identify controller data structure. */
#define NVME_IDC_SN		4	/* serial number, 20 bytes */
#define NVME_IDC_MN		24	/* model number, 40 bytes */
#define NVME_IDC_MDTS		77	/* maximum data transfer size */
#define NVME_IDC_NN		516	/* number of namespaces, 32 bits */
#define NVME_IDC_VWC		525	/* volatile write cache */

/* Offsets in the identify namespace data structure. */
#define NVME_IDN_NSZE		0	/* namespace size in blocks, 64 bits */
#define NVME_IDN_FLBAS		26	/* formatted LBA size */
#define NVME_IDN_LBAF		128	/* LBA formats, 4 bytes each */

#endif /* _NVME_H */
