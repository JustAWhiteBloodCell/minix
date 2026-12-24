#define _SYSTEM 1

#include <minix/type.h>
#include <minix/const.h>
#include <minix/com.h>
#include <minix/syslib.h>
#include <sys/param.h>
#include <sys/mman.h>
#include <assert.h>
#include <unistd.h>
#include <errno.h>
#include <libexec.h>
#include <string.h>
#include <machine/elf.h>
#include <machine/vmparam.h>
#include <machine/memory.h>
#include <minix/syslib.h>

/* For verbose logging */
#define ELF_DEBUG 0

static int check_header(Elf_Ehdr *hdr);

/* The program header table must be in the part of the file that the caller
 * read: hdr_len bytes from the start.
 */
static int elf_sane(Elf_Ehdr *hdr, size_t hdr_len)
{
  if (check_header(hdr) != OK) {
     return 0;
  }

  if((hdr->e_type != ET_EXEC) && (hdr->e_type != ET_DYN)) {
     return 0;
  }

  if (hdr->e_phoff > hdr_len ||
      (size_t) hdr->e_phentsize * hdr->e_phnum > hdr_len - hdr->e_phoff) {
#if ELF_DEBUG
	printf("libexec: peculiar phoff\n");
#endif
     return 0;
  }

  return 1;
}

static int elf_ph_sane(Elf_Phdr *phdr)
{
  if (rounddown((uintptr_t)phdr, sizeof(Elf_Addr)) != (uintptr_t)phdr) {
     return 0;
  }
  return 1;
}

static int elf_unpack(char *exec_hdr,
	size_t hdr_len, Elf_Ehdr **hdr, Elf_Phdr **phdr)
{
  if(hdr_len < sizeof(Elf_Ehdr))
	return ENOEXEC;

  *hdr = (Elf_Ehdr *) exec_hdr;
  if(!elf_sane(*hdr, hdr_len)) {
  	return ENOEXEC;
  }
  *phdr = (Elf_Phdr *)(exec_hdr + (*hdr)->e_phoff);
  if(!elf_ph_sane(*phdr)) {
  	return ENOEXEC;
  }
  return OK;
}

#define IS_ELF(ehdr)	((ehdr).e_ident[EI_MAG0] == ELFMAG0 && \
			 (ehdr).e_ident[EI_MAG1] == ELFMAG1 && \
			 (ehdr).e_ident[EI_MAG2] == ELFMAG2 && \
			 (ehdr).e_ident[EI_MAG3] == ELFMAG3)

static int check_header(Elf_Ehdr *hdr)
{
  if (!IS_ELF(*hdr) ||
      hdr->e_ident[EI_DATA] != ELF_TARG_DATA ||
      hdr->e_ident[EI_VERSION] != EV_CURRENT ||
      hdr->e_phentsize != sizeof(Elf_Phdr) ||
      hdr->e_version != ELF_TARG_VER)
      return ENOEXEC;

  return OK;
}

/* Return >0 if there is an ELF interpreter (i.e. it is a dynamically linked
 * executable) and we could extract it successfully.
 * Return 0 if there isn't one.
 * Return <0 on error.
 */
int elf_has_interpreter(char *exec_hdr,		/* executable header */
		size_t hdr_len, char *interp, size_t maxsz)
{
  Elf_Ehdr *hdr = NULL;
  Elf_Phdr *phdr = NULL;
  int e, i;

  if((e=elf_unpack(exec_hdr, hdr_len, &hdr, &phdr)) != OK) return 0;

  for (i = 0; i < hdr->e_phnum; i++) {
      switch (phdr[i].p_type) {
      case PT_INTERP:
      	  if(!interp) return 1;
      	  if(phdr[i].p_filesz >= maxsz)
	  	return -1;
	  if(phdr[i].p_offset + phdr[i].p_filesz >= hdr_len)
	  	return -1;
	  memcpy(interp, exec_hdr + phdr[i].p_offset, phdr[i].p_filesz);
	  interp[phdr[i].p_filesz] = '\0';
	  return 1;
      default:
	  continue;
      }
  }
  return 0;
}

/* Find the address of the program headers in the memory image of the
 * executable. Return OK and set *phdr_addr, or return ENOEXEC if no segment
 * contains the program headers.
 */
int elf_phdr(char *exec_hdr, size_t hdr_len, vir_bytes *phdr_addr)
{
  Elf_Ehdr *hdr = NULL;
  Elf_Phdr *phdr = NULL;
  int e, i;

  if((e=elf_unpack(exec_hdr, hdr_len, &hdr, &phdr)) != OK) return e;

  for (i = 0; i < hdr->e_phnum; i++) {
	if (phdr[i].p_type == PT_PHDR) {
		*phdr_addr = phdr[i].p_vaddr;
		return OK;
	}
  }

  for (i = 0; i < hdr->e_phnum; i++) {
	if (phdr[i].p_type == PT_LOAD && phdr[i].p_offset <= hdr->e_phoff &&
	    hdr->e_phoff < phdr[i].p_offset + phdr[i].p_filesz) {
		*phdr_addr = phdr[i].p_vaddr + (hdr->e_phoff - phdr[i].p_offset);
		return OK;
	}
  }

  return ENOEXEC;
}

/* Load the PT_LOAD segments of the ELF image in 'execi'. With 'with_stack',
 * also make the stack below stack_high.
 */
static int load_elf(struct exec_info *execi, int with_stack)
{
	Elf_Ehdr *hdr = NULL;
	Elf_Phdr *phdr = NULL;
	int e, i = 0;
	int first = 1;
	vir_bytes startv = 0, endv = 0, stacklow = 0;

	assert(execi != NULL);
	assert(execi->hdr != NULL);

	if((e=elf_unpack(execi->hdr, execi->hdr_len, &hdr, &phdr)) != OK) {
		return e;
	 }

	/* A new image starts with the dynamic linker, which does not need
	 * an interpreter itself. A program with an interpreter can go into
	 * an image that has its dynamic linker (libexec_load_elf_segments()).
	 */
	i = elf_has_interpreter(execi->hdr, execi->hdr_len, NULL, 0);
	if(i > 0 && with_stack) {
	      return ENOEXEC;
	}

	if (with_stack) {
		execi->stack_size = roundup(execi->stack_size, PAGE_SIZE);
		execi->stack_high = rounddown(execi->stack_high, PAGE_SIZE);
		stacklow = execi->stack_high - execi->stack_size;
	}

	assert(execi->copymem);
	assert(execi->clearmem);
	assert(execi->allocmem_prealloc_cleared);
	assert(execi->allocmem_prealloc_junk);
	assert(execi->allocmem_ondemand);

	for (i = 0; i < hdr->e_phnum; i++) {
		Elf_Phdr *ph = &phdr[i];
		off_t file_limit = ph->p_offset + ph->p_filesz;
		/* sanity check binary before wiping out the target process */
		if(execi->filesize < file_limit) {
			return ENOEXEC;
		}
	}

	if(execi->clearproc) execi->clearproc(execi);

	for (i = 0; i < hdr->e_phnum; i++) {
		vir_bytes seg_membytes, page_offset, p_vaddr, vaddr;
		vir_bytes chunk, vfileend, vmemend;
		off_t foffset, fbytes;
		Elf_Phdr *ph = &phdr[i];
		int try_mmap = 1;
		u16_t clearend = 0;
		int pagechunk;
		int mmap_prot = PROT_READ;

#if ELF_DEBUG
			printf("libexec: -------------------\n");
			printf("libexec: phdr %x (%d)\n", (uint32_t)ph, i);
#endif
		if(!(ph->p_flags & PF_R)) {
			printf("libexec: warning: unreadable segment\n");
		}

		if(ph->p_flags & PF_W) {
			mmap_prot |= PROT_WRITE;
#if ELF_DEBUG
			printf("libexec: adding PROT_WRITE\n");
#endif
		} else {
#if ELF_DEBUG
			printf("libexec: not adding PROT_WRITE\n");
#endif
		}

		if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;

		if((ph->p_vaddr % PAGE_SIZE) != (ph->p_offset % PAGE_SIZE)) {
			printf("libexec: unaligned ELF program?\n");
			try_mmap = 0;
		}

		if(!execi->memmap) {
			try_mmap = 0;
		}

		foffset = ph->p_offset;
		fbytes = ph->p_filesz;
		vaddr = p_vaddr = ph->p_vaddr + execi->load_offset;
		seg_membytes = ph->p_memsz;

		page_offset = vaddr % PAGE_SIZE;
		vaddr -= page_offset;
		foffset -= page_offset;
		seg_membytes += page_offset;
		fbytes += page_offset;
		vfileend  = p_vaddr + ph->p_filesz;

		/* if there's usable memory after the file end, we have
		 * to tell VM to clear the memory part of the page when it's
		 * mapped in
		 */
		if((pagechunk = (vfileend % PAGE_SIZE))
			&& ph->p_filesz < ph->p_memsz) {
			clearend = PAGE_SIZE - pagechunk;
		}

		seg_membytes = roundup(seg_membytes, PAGE_SIZE);
		fbytes = roundup(fbytes, PAGE_SIZE);

		if(first || startv > vaddr) startv = vaddr;
		if(endv < vaddr + seg_membytes) endv = vaddr + seg_membytes;
		first = 0;

		if ((ph->p_flags & PF_X) != 0 && execi->text_size < seg_membytes)
			execi->text_size = seg_membytes;
		else
			execi->data_size = seg_membytes;

		if(try_mmap && execi->memmap(execi, vaddr, fbytes, foffset, clearend, mmap_prot) == OK) {
#if ELF_DEBUG
			printf("libexec: mmap 0x%lx-0x%llx done, clearend 0x%x\n",
				vaddr, vaddr+fbytes, clearend);
#endif

			if((off_t)seg_membytes > fbytes) {
				int rem_mem = seg_membytes - fbytes;;
				vir_bytes remstart = vaddr + fbytes;
				if(execi->allocmem_ondemand(execi,
					remstart, rem_mem) != OK) {
					printf("libexec: mmap extra mem failed\n");
					return ENOMEM;
				}
#if ELF_DEBUG
				else printf("libexec: allocated 0x%lx-0x%lx\n",

					remstart, remstart+rem_mem);
#endif
			}
		} else {
			/* make us some memory */
			if(execi->allocmem_prealloc_junk(execi, vaddr, seg_membytes) != OK) {
				if(execi->clearproc) execi->clearproc(execi);
				return ENOMEM;
			}

#if ELF_DEBUG
			printf("libexec: mmapped 0x%lx-0x%lx\n", vaddr, vaddr+seg_membytes);
#endif

			/* Copy executable section into it */
			if(execi->copymem(execi, ph->p_offset, p_vaddr, ph->p_filesz) != OK) {
				if(execi->clearproc) execi->clearproc(execi);
				return ENOMEM;
			}

#if ELF_DEBUG
			printf("libexec: copied 0x%lx-0x%lx\n", p_vaddr, p_vaddr+ph->p_filesz);
#endif

			/* Clear remaining bits */
			vmemend = vaddr + seg_membytes;
			if((chunk = p_vaddr - vaddr) > 0) {
#if ELF_DEBUG
				printf("libexec: start clearing 0x%lx-0x%lx\n", vaddr, vaddr+chunk);
#endif
				execi->clearmem(execi, vaddr, chunk);
			}
	
			if((chunk = vmemend - vfileend) > 0) {
#if ELF_DEBUG
				printf("libexec: end clearing 0x%lx-0x%lx\n", vfileend, vfileend+chunk);
#endif
				execi->clearmem(execi, vfileend, chunk);
			}
		}
	}

	/* Make it a stack */
	if(with_stack && execi->allocmem_ondemand(execi, stacklow,
	    execi->stack_size) != OK) {
		if(execi->clearproc) execi->clearproc(execi);
		return ENOMEM;
	}

#if ELF_DEBUG
	printf("libexec: stack mmapped 0x%lx-0x%lx\n", stacklow, stacklow+execi->stack_size);
#endif

	/* record entry point and lowest load vaddr for caller */
	execi->pc = hdr->e_entry + execi->load_offset;
	execi->load_base = startv;
	execi->load_end = endv;

	return OK;
}


int libexec_load_elf(struct exec_info *execi)
{
	return load_elf(execi, TRUE /*with_stack*/);
}

/* Load an ELF image into a process that already has a program and a stack,
 * for example the FreeBSD shim, or a FreeBSD program next to its dynamic
 * linker (docs/freebsd-compat.md). The caller sets clearproc to NULL.
 */
int libexec_load_elf_segments(struct exec_info *execi)
{
	assert(execi->clearproc == NULL);
	return load_elf(execi, FALSE /*with_stack*/);
}

/* Return TRUE if the ELF image in 'exec_hdr' is a FreeBSD program: it has
 * the ABI note "FreeBSD" (NT_FREEBSD_ABI_TAG), or no note of a different
 * system and ELFOSABI_FREEBSD in the header. A program with the note
 * "Minix" is a MINIX program. Only the notes in the first hdr_len bytes
 * count.
 */
#define NOTE_ABI_TAG		1	/* NT_FREEBSD_ABI_TAG, NetBSD and MINIX */
#define NOTE_NAME_FREEBSD	"FreeBSD"
#define NOTE_NAME_MINIX		"Minix"

static int note_is(Elf_Nhdr *nh, const char *name, const char *want,
	size_t wantsz)
{
	return nh->n_type == NOTE_ABI_TAG && nh->n_namesz == wantsz &&
	    memcmp(name, want, wantsz) == 0;
}

int elf_is_freebsd(char *exec_hdr, size_t hdr_len)
{
	Elf_Ehdr *hdr = NULL;
	Elf_Phdr *phdr = NULL;
	Elf_Nhdr *nh;
	size_t off, end, namesz, descsz;
	const char *name;
	int i;

	if (elf_unpack(exec_hdr, hdr_len, &hdr, &phdr) != OK)
		return FALSE;

	for (i = 0; i < hdr->e_phnum; i++) {
		if (phdr[i].p_type != PT_NOTE)
			continue;
		off = phdr[i].p_offset;
		if (off >= hdr_len || phdr[i].p_filesz > hdr_len - off)
			continue;
		end = off + phdr[i].p_filesz;
		while (end - off >= sizeof(*nh)) {
			nh = (Elf_Nhdr *) (exec_hdr + off);
			namesz = roundup(nh->n_namesz, 4);
			descsz = roundup(nh->n_descsz, 4);
			off += sizeof(*nh);
			if (namesz > end - off || descsz > end - off - namesz)
				break;
			name = exec_hdr + off;
			if (note_is(nh, name, NOTE_NAME_FREEBSD,
			    sizeof(NOTE_NAME_FREEBSD)))
				return TRUE;
			if (note_is(nh, name, NOTE_NAME_MINIX,
			    sizeof(NOTE_NAME_MINIX)))
				return FALSE;
			off += namesz + descsz;
		}
	}

	return hdr->e_ident[EI_OSABI] == ELFOSABI_FREEBSD;
}
