OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH("i386:x86-64")
ENTRY(MINIX)

/*
 * The boot loader loads the kernel at _kern_phys_base. The 32-bit entry
 * code (.boot) runs at its physical address. All other code runs at the
 * kernel base in the top 2 GB: virtual address = physical address +
 * _kern_offset.
 *
 * The image is at 16 MB, as Linux: a UEFI firmware can keep memory below 16 MB
 * for itself (OVMF keeps 8 to 9 MB).
 */
_kern_phys_base = 0x01000000;
_kern_offset = 0xFFFFFFFF80000000;

SECTIONS
{
	. = _kern_phys_base;
	.boot : { *(.boot) }

	. = ALIGN(4096);
	. += _kern_offset;
	_kern_vir_base = .;

	. = ALIGN(4096); usermapped_start = .;
	.usermapped_glo : AT(ADDR(.usermapped_glo) - _kern_offset) { *(.usermapped_glo) }
	. = ALIGN(4096); usermapped_nonglo_start = .;
	.usermapped : AT(ADDR(.usermapped) - _kern_offset) { *(.usermapped) }
	. = ALIGN(4096); usermapped_end = .;
	.text             : AT(ADDR(.text) - _kern_offset) { *(.text*) }
	.data ALIGN(4096) : AT(ADDR(.data) - _kern_offset) { *(.data .data.* .rodata* .got .got.plt) }
	. = ALIGN(4096);
	.bss ALIGN(4096)  : AT(ADDR(.bss) - _kern_offset) { *(.bss* COMMON)
		/* The size of the whole image, from _kern_phys_base. */
		_kern_size = . - _kern_offset - _kern_phys_base;
	}
	_end = .;

	/DISCARD/ : { *(.note.GNU-stack) *(.comment) *(.eh_frame) }
}
