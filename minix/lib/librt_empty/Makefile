# librt: an empty library. POSIX puts the realtime functions (clock_gettime(),
# timer_create(), mq_open(), sem_open(), the aio functions) in -lrt; MINIX-CS
# has them in libc. Programs that link with -lrt (for example libevdev) find
# this library.
.include <bsd.own.mk>

USE_SHLIBDIR= yes

LIB=	rt

LDFLAGS+=       -nodefaultlibs

SRCS+= empty.c

.include <bsd.lib.mk>
