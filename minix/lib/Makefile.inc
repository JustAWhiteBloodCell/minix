WARNS?=		5

# The system services link these libraries: no implicit use of the FPU.
# See share/mk/minix.service.mk.
.if ${MACHINE_ARCH} == "x86_64"
COPTS+= -mno-implicit-float
.endif
