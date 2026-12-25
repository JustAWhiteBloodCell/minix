#ifndef FPU_H
#define FPU_H

/*
 * Memory image of the FXSAVE instruction in 64-bit mode. The kernel uses
 * FXSAVE (or XSAVE) on all x86_64 processors.
 */
struct xfp_save {
	u16_t fp_control;       /* control */
	u16_t fp_status;        /* status */
	u16_t fp_tag;           /* register tags (abridged) */
	u16_t fp_opcode;        /* opcode of failed instruction */
	u64_t fp_rip;           /* rip at failed instruction */
	u64_t fp_rdp;           /* data address */
	u32_t fp_mxcsr;         /* MXCSR */
	u32_t fp_mxcsr_mask;    /* MXCSR_MASK */
	u16_t fp_st_regs[8][8]; /* 128 bytes for ST/MM regs */
	u32_t fp_xreg_word[64]; /* 16 XMM registers of 128 bits */
	u32_t fp_padding[12];
	/*
	 * The last 48 bytes are free for software: FXSAVE and XSAVE do not
	 * write them. In a signal context, they tell where the upper halves of
	 * the YMM registers are (struct fpu_ext).
	 */
	u32_t fp_sw_reserved[12];
};

/*
 * The upper halves of the 16 YMM registers of a signal context. The kernel
 * puts them on the stack below the signal frame (256 bytes), and writes this
 * structure into fp_sw_reserved. sigreturn(2) loads them again. A context
 * without FPU_EXT_MAGIC has no AVX part.
 */
struct fpu_ext {
	u32_t fe_magic;		/* FPU_EXT_MAGIC */
	u32_t fe_size;		/* FPU_EXT_YMM_SIZE */
	u64_t fe_addr;		/* the address of the upper halves */
};

#define FPU_EXT_MAGIC		0x4d4d5958	/* "XYMM" */
#define FPU_EXT_YMM_SIZE	256

#define FPU_XFP_SIZE		512

union fpu_state_u {
	struct xfp_save xfp_regs;
};

#endif /* #ifndef FPU_H */
