.include <bsd.own.mk>

# The page table of x86_64 (four levels, see arch/x86_64/pagetable.c)
# replaces the two-level page table of pagetable.c.
.PATH: ${.CURDIR}/arch/${MACHINE_ARCH}
SRCS:= ${SRCS:Npagetable.c} pagetable_x86_64.c
