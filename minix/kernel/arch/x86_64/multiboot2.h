#ifndef _X86_64_MULTIBOOT2_H
#define _X86_64_MULTIBOOT2_H

/*
 * The parts of the Multiboot2 specification that the kernel uses. GRUB uses
 * Multiboot2 to start the kernel on a computer with UEFI: only Multiboot2
 * gives the address of the ACPI tables and the frame buffer.
 */

/* The header in the kernel image. */
#define MULTIBOOT2_HEADER_MAGIC		0xe85250d6
#define MULTIBOOT2_ARCH_I386		0	/* 32-bit protected mode */
#define MULTIBOOT2_HEADER_TAG_END	0
#define MULTIBOOT2_HEADER_TAG_FB	5	/* a graphics mode */
#define MULTIBOOT2_HEADER_TAG_ALIGN	6	/* modules on page limits */
#define MULTIBOOT2_HEADER_OPTIONAL	1

/* The value of %eax at the start of the kernel. */
#define MULTIBOOT2_INFO_MAGIC		0x36d76289

/* The boot information is a list of tags. Each tag starts at a multiple of
 * 8 bytes.
 */
#define MULTIBOOT2_TAG_END		0
#define MULTIBOOT2_TAG_CMDLINE		1
#define MULTIBOOT2_TAG_MODULE		3
#define MULTIBOOT2_TAG_MMAP		6
#define MULTIBOOT2_TAG_FRAMEBUFFER	8
#define MULTIBOOT2_TAG_EFI64		12	/* the EFI system table */
#define MULTIBOOT2_TAG_ACPI_OLD		14	/* a copy of the RSDP, 1.0 */
#define MULTIBOOT2_TAG_ACPI_NEW		15	/* a copy of the RSDP, 2.0 */
#define MULTIBOOT2_TAG_ALIGN		8

#define MULTIBOOT2_FB_TYPE_RGB		1

#ifndef __ASSEMBLY__
struct multiboot2_info {
	u32_t	total_size;
	u32_t	reserved;
	/* The tags follow. */
};

struct multiboot2_tag {
	u32_t	type;
	u32_t	size;		/* with this header */
};

struct multiboot2_tag_string {		/* CMDLINE */
	struct multiboot2_tag tag;
	char	string[];
};

struct multiboot2_tag_module {
	struct multiboot2_tag tag;
	u32_t	mod_start;
	u32_t	mod_end;
	char	string[];
};

struct multiboot2_mmap_entry {
	u64_t	addr;
	u64_t	len;
	u32_t	type;		/* the types of Multiboot 1 */
	u32_t	reserved;
};

struct multiboot2_tag_mmap {
	struct multiboot2_tag tag;
	u32_t	entry_size;
	u32_t	entry_version;
	/* The entries follow. */
};

struct multiboot2_tag_framebuffer {
	struct multiboot2_tag tag;
	u64_t	addr;
	u32_t	pitch;
	u32_t	width;
	u32_t	height;
	u8_t	bpp;
	u8_t	type;
	u16_t	reserved;
	/* For MULTIBOOT2_FB_TYPE_RGB: */
	u8_t	red_pos, red_size;
	u8_t	green_pos, green_size;
	u8_t	blue_pos, blue_size;
};

struct multiboot2_tag_efi64 {
	struct multiboot2_tag tag;
	u64_t	pointer;
};
#endif /* !__ASSEMBLY__ */

#endif /* _X86_64_MULTIBOOT2_H */
