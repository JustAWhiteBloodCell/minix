#ifndef _X86_64_TYPES_H
#define _X86_64_TYPES_H

#include <minix/sys_config.h>
#include <machine/stackframe.h>
#include <machine/fpu.h>
#include <sys/cdefs.h>

struct segdesc_s {		/* segment descriptor for long mode */
  u16_t limit_low;
  u16_t base_low;
  u8_t base_middle;
  u8_t access;		/* |P|DL|1|X|E|R|A| */
  u8_t granularity;	/* |G|D|L|A|LIMT| */
  u8_t base_high;
} __attribute__((packed));

struct gatedesc_s {		/* interrupt and trap gates have 16 bytes */
  u16_t offset_low;
  u16_t selector;
  u8_t ist;                     /* |00000|IST| */
  u8_t p_dpl_type;              /* |P|DL|0|TYPE| */
  u16_t offset_middle;
  u32_t offset_high;
  u32_t reserved;
} __attribute__((packed));

struct desctableptr_s {
  u16_t limit;
  u64_t base;
} __attribute__((packed));

typedef struct segframe {
	reg_t	p_cr3;		/* page table root */
	u64_t	*p_cr3_v;
	char	*fpu_state;
	int	p_kern_trap_style;
	reg_t	p_tls_base;	/* value of MSR_FS_BASE (TLS) */
	reg_t	p_gs_base;	/* value of MSR_GS_BASE in user mode */
	reg_t	p_shim;		/* entry of the FreeBSD shim, or 0 */
} segframe_t;

struct cpu_info {
	u8_t	vendor;
	u8_t	family;
	u8_t	model;
	u8_t	stepping;
	u32_t	freq;		/* in MHz */
	u32_t	flags[2];
};

typedef u32_t atomic_t;	/* access to an aligned 32bit value is atomic */

#endif /* #ifndef _X86_64_TYPES_H */
