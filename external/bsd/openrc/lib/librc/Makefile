# librc: services, runlevels, dependencies and the state of the services.

LIBISPRIVATE=	yes
LIB=		rc

SRCS=		librc.c librc-daemon.c librc-depend.c librc-misc.c \
		librc-stringlist.c

.include "../../Makefile.inc"

.PATH:		${DIST}/src/librc

# The directories that hold the init.d and conf.d directories of the
# services (meson option rc_path): the base system, then pkgsrc. Do not
# put /libexec/rc here: its init.d is the state directory of the
# services, which changes at each start and stop, and OpenRC would make
# the dependency tree again each time.
CPPFLAGS+=	-D_RC_PATH='"/etc","/usr/pkg/etc"'

.include <bsd.lib.mk>
