
/*
 * The first C code of the kernel. head.S calls pre_init() in long mode with
 * the boot page table, which maps the first 4 GB of physical memory at the
 * direct map. The kernel reads the multiboot information through the direct
 * map.
 */

#include <assert.h>
#include <stdlib.h>
#include <minix/minlib.h>
#include <minix/board.h>
#include <sys/reboot.h>
#include <machine/partition.h>
#include "string.h"
#include "direct_utils.h"
#include "multiboot2.h"
#include "serial.h"
#include "glo.h"

#if USE_SYSDEBUG
#define MULTIBOOT_VERBOSE 1
#endif

/* The boot information that pre_init() makes for kmain(). */
static kinfo_t boot_kinfo;

/* String length used for mb_itoa */
#define ITOA_BUFFER_SIZE 20

static int mb_set_param(char *bigbuf, char *name, char *value, kinfo_t *cbi) 
{
	char *p = bigbuf;
	char *bufend = bigbuf + MULTIBOOT_PARAM_BUF_SIZE;
	char *q;
	int namelen = strlen(name);
	int valuelen = strlen(value);

	/* Some variables we recognize */
	if(!strcmp(name, SERVARNAME)) { cbi->do_serial_debug = 1; }
	if(!strcmp(name, SERBAUDVARNAME)) { cbi->serial_debug_baud = atoi(value); }

	/* Delete the item if already exists */
	while (*p) {
		if (strncmp(p, name, namelen) == 0 && p[namelen] == '=') {
			q = p;
			while (*q) q++;
			for (q++; q < bufend; q++, p++)
				*p = *q;
			break;
		}
		while (*p++)
			;
		p++;
	}
	
	for (p = bigbuf; p < bufend && (*p || *(p + 1)); p++)
		;
	if (p > bigbuf) p++;
	
	/* Make sure there's enough space for the new parameter */
	if (p + namelen + valuelen + 3 > bufend)
		return -1;
	
	strcpy(p, name);
	p[namelen] = '=';
	strcpy(p + namelen + 1, value);
	p[namelen + valuelen + 1] = 0;
	p[namelen + valuelen + 2] = 0;
	return 0;
}

int overlaps(multiboot_module_t *mod, int n, int cmp_mod)
{
	multiboot_module_t *cmp = &mod[cmp_mod];
	int m;

#define INRANGE(mod, v) ((v) >= mod->mod_start && (v) < mod->mod_end)
#define OVERLAP(mod1, mod2) (INRANGE(mod1, mod2->mod_start) || \
			INRANGE(mod1, mod2->mod_end-1))
	for(m = 0; m < n; m++) {
		multiboot_module_t *thismod = &mod[m];
		if(m == cmp_mod) continue;
		if(OVERLAP(thismod, cmp))
			return 1;
	}
	return 0;
}

#define BUF 1024
static char cmdline[BUF];

/*
 * Get the command line, the module list and the memory map from the boot
 * information of Multiboot 1.
 */
static void get_multiboot1(u32_t ebx, kinfo_t *cbi)
{
	multiboot_memory_map_t *mmap;
	multiboot_info_t *mbi = &cbi->mbi;
	char *p, *end;

	memcpy((void *) mbi, PHYS_TO_VIR(ebx), sizeof(*mbi));

	if (mbi->mi_flags & MULTIBOOT_INFO_HAS_CMDLINE)
		strlcpy(cmdline, PHYS_TO_VIR(mbi->mi_cmdline), BUF);

	assert(mbi->mi_flags & MULTIBOOT_INFO_HAS_MODS);
	assert(mbi->mi_mods_count < MULTIBOOT_MAX_MODS);
	memcpy(&cbi->module_list, PHYS_TO_VIR(mbi->mi_mods_addr),
		mbi->mi_mods_count * sizeof(multiboot_module_t));

	/* mem_map has a variable layout */
	if(mbi->mi_flags & MULTIBOOT_INFO_HAS_MMAP) {
		p = PHYS_TO_VIR(mbi->mmap_addr);
		end = p + mbi->mmap_length;

		for (; p < end; p += mmap->mm_size + sizeof(mmap->mm_size)) {
			mmap = (multiboot_memory_map_t *) p;
			if(mmap->mm_type != MULTIBOOT_MEMORY_AVAILABLE) continue;
			add_memmap(cbi, mmap->mm_base_addr, mmap->mm_length);
		}
	} else {
		assert(mbi->mi_flags & MULTIBOOT_INFO_HAS_MEMORY);
		add_memmap(cbi, 0, mbi->mi_mem_lower*1024);
		add_memmap(cbi, 0x100000, mbi->mi_mem_upper*1024);
	}
}

/* Add the free memory of the memory map of Multiboot2. */
static void get_multiboot2_mmap(struct multiboot2_tag_mmap *mmap, kinfo_t *cbi)
{
	struct multiboot2_mmap_entry *entry;
	char *p = (char *) (mmap + 1), *end = (char *) mmap + mmap->tag.size;
	u64_t start = 0, limit = 0;

	/* A UEFI memory map has many entries, one for each use of the memory.
	 * Join the entries that follow each other.
	 */
	for (; p < end; p += mmap->entry_size) {
		entry = (struct multiboot2_mmap_entry *) p;
		if (entry->type != MULTIBOOT_MEMORY_AVAILABLE)
			continue;
		if (entry->addr != limit) {
			add_memmap(cbi, start, limit - start);
			start = entry->addr;
		}
		limit = entry->addr + entry->len;
	}
	add_memmap(cbi, start, limit - start);
}

static void get_multiboot2_fb(struct multiboot2_tag_framebuffer *tag,
	struct kinfo_fb *fb)
{
	if (tag->type != MULTIBOOT2_FB_TYPE_RGB ||
	    (tag->bpp != 32 && tag->bpp != 24) ||
	    tag->red_size != 8 || tag->green_size != 8 || tag->blue_size != 8)
		return;

	fb->addr = tag->addr;
	fb->pitch = tag->pitch;
	fb->width = tag->width;
	fb->height = tag->height;
	fb->bpp = tag->bpp;
	fb->red_pos = tag->red_pos;
	fb->green_pos = tag->green_pos;
	fb->blue_pos = tag->blue_pos;
}

/*
 * Get the same data from the boot information of Multiboot2, and also the
 * RSDP of ACPI, the EFI system table and the frame buffer.
 */
static void get_multiboot2(u32_t ebx, kinfo_t *cbi)
{
	struct multiboot2_info *info = PHYS_TO_VIR(ebx);
	struct multiboot2_tag *tag;
	struct multiboot2_tag_module *mod;
	multiboot_info_t *mbi = &cbi->mbi;
	char *p = (char *) (info + 1), *end = (char *) info + info->total_size;
	phys_bytes rsdp_end = 0;

	for (; p < end; p += roundup(tag->size, MULTIBOOT2_TAG_ALIGN)) {
		tag = (struct multiboot2_tag *) p;
		if (tag->type == MULTIBOOT2_TAG_END)
			break;

		switch (tag->type) {
		case MULTIBOOT2_TAG_CMDLINE:
			strlcpy(cmdline,
			    ((struct multiboot2_tag_string *) tag)->string, BUF);
			break;
		case MULTIBOOT2_TAG_MODULE:
			mod = (struct multiboot2_tag_module *) tag;
			assert(mbi->mi_mods_count < MULTIBOOT_MAX_MODS - 1);
			cbi->module_list[mbi->mi_mods_count].mod_start =
			    mod->mod_start;
			cbi->module_list[mbi->mi_mods_count].mod_end =
			    mod->mod_end;
			mbi->mi_mods_count++;
			mbi->mi_flags |= MULTIBOOT_INFO_HAS_MODS;
			break;
		case MULTIBOOT2_TAG_MMAP:
			get_multiboot2_mmap((struct multiboot2_tag_mmap *) tag,
			    cbi);
			break;
		case MULTIBOOT2_TAG_FRAMEBUFFER:
			get_multiboot2_fb(
			    (struct multiboot2_tag_framebuffer *) tag, &cbi->fb);
			break;
		case MULTIBOOT2_TAG_EFI64:
			cbi->efi_systab =
			    ((struct multiboot2_tag_efi64 *) tag)->pointer;
			break;
		case MULTIBOOT2_TAG_ACPI_OLD:
			if (cbi->acpi_rsdp != 0)
				break;	/* the new RSDP is better */
			/* FALLTHROUGH */
		case MULTIBOOT2_TAG_ACPI_NEW:
			cbi->acpi_rsdp = ebx + ((char *) (tag + 1) -
			    (char *) info);
			rsdp_end = ebx + (p - (char *) info) + tag->size;
			break;
		}
	}

	/* The ACPI driver reads the RSDP later: this memory is not free. */
	if (cbi->acpi_rsdp != 0)
		cut_memmap(cbi, cbi->acpi_rsdp, rsdp_end);
}

static void get_parameters(u32_t magic, u32_t ebx, kinfo_t *cbi)
{
	multiboot_info_t *mbi = &cbi->mbi;
	static char var[BUF];
	static char value[BUF];
	int var_i,value_i, m, k;
	char *p;
	extern char _kern_phys_base, _kern_vir_base, _kern_size;
	phys_bytes kernbase = (phys_bytes) &_kern_phys_base,
		kernsize = (phys_bytes) &_kern_size;

	/* Set various bits of info for the higher-level kernel. */
	cbi->mem_high_phys = 0;
	cbi->user_sp = (vir_bytes) &_kern_vir_base;
	cbi->vir_kern_start = (vir_bytes) &_kern_vir_base;
	/* The boot code in .boot stays: it is one page. */
	cbi->bootstrap_start = 0;
	cbi->bootstrap_len = 0;
	cbi->kmess = &kmess;

	/* set some configurable defaults */
	cbi->do_serial_debug = 0;
	cbi->serial_debug_baud = 115200;

	/* get our own copy of the boot information */
	cbi->mmap_size = 0;
	if (magic == MULTIBOOT2_INFO_MAGIC)
		get_multiboot2(ebx, cbi);
	else
		get_multiboot1(ebx, cbi);

	/* parse boot command line: override values with its arguments */
	p = cmdline;
	while (*p) {
		var_i = 0;
		value_i = 0;
		while (*p == ' ') p++;
		if (!*p) break;
		while (*p && *p != '=' && *p != ' ' && var_i < BUF - 1) 
			var[var_i++] = *p++ ;
		var[var_i] = 0;
		if (*p++ != '=') continue; /* skip if not name=value */
		while (*p && *p != ' ' && value_i < BUF - 1) 
			value[value_i++] = *p++ ;
		value[value_i] = 0;
		
		mb_set_param(cbi->param_buf, var, value, cbi);
	}


        /* let higher levels know what we are booting on */
        mb_set_param(cbi->param_buf, ARCHVARNAME, (char *)get_board_arch_name(BOARD_ID_INTEL), cbi);
	mb_set_param(cbi->param_buf, BOARDVARNAME,(char *)get_board_name(BOARD_ID_INTEL) , cbi);

	/* move user stack/data down to leave a gap to catch kernel
	 * stack overflow; and to distinguish kernel and user addresses
	 * at a glance (0xf.. vs 0xe..) 
	 */
	cbi->user_sp = USR_STACKTOP;
	cbi->user_end = USR_DATATOP;

	cbi->kernel_allocated_bytes = (phys_bytes) &_kern_size;

	assert(mbi->mi_mods_count > 0);

	/* Sanity check: the kernel nor any of the modules may overlap
	 * with each other. Pretend the kernel is an extra module for a
	 * second.
	 */
	k = mbi->mi_mods_count;
	assert(k < MULTIBOOT_MAX_MODS);
	cbi->module_list[k].mod_start = kernbase;
	cbi->module_list[k].mod_end = kernbase + kernsize;
	cbi->mods_with_kernel = mbi->mi_mods_count+1;
	cbi->kern_mod = k;

	for(m = 0; m < cbi->mods_with_kernel; m++) {
#if 0
		printf("checking overlap of module %08lx-%08lx\n",
		  cbi->module_list[m].mod_start, cbi->module_list[m].mod_end);
#endif
		if(overlaps(cbi->module_list, cbi->mods_with_kernel, m))
			panic("overlapping boot modules/kernel");
		/* We cut out the bits of memory that we know are
		 * occupied by the kernel and boot modules.
		 */
		cut_memmap(cbi,
			cbi->module_list[m].mod_start, 
			cbi->module_list[m].mod_end);
	}
}

kinfo_t *pre_init(u32_t magic, u32_t ebx)
{
	assert(magic == MULTIBOOT_INFO_MAGIC || magic == MULTIBOOT2_INFO_MAGIC);

	/* The kernel may use memory of the free list. */
	kernel_may_alloc = 1;

	/* Get our own copy boot params pointed to by ebx.
	 * Here we find out whether we should do serial output.
	 */
	get_parameters(magic, ebx, &boot_kinfo);

	/* Done, return boot info so it can be passed to kmain(). */
	return &boot_kinfo;
}
