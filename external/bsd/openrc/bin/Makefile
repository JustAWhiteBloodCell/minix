# The programs of OpenRC. Some programs have more than one name: the
# program examines the name that started it (einfo, ewarn, ...).

NOMAN=		# The manual pages are in ../man.

.include "../Makefile.inc"

RCBIN=		${OPENRC_LIBEXECDIR}/bin
RCSBIN=		${OPENRC_LIBEXECDIR}/sbin

.for d in checkpath einfo fstabinfo is_newer_than is_older_than \
    mark_service mountinfo openrc openrc-run rc-abort rc-depend rc-service \
    rc-status rc-update service shell_var start-stop-daemon \
    supervise-daemon swclock value
.PATH:		${DIST}/src/${d}
.endfor

# Programs in /sbin and /bin.
PROGS=		openrc openrc-run rc-service rc-update start-stop-daemon \
		supervise-daemon rc-status
SRCS.openrc=	rc.c rc-logger.c
BINDIR.openrc=	/sbin
BINDIR.openrc-run= /sbin
BINDIR.rc-service= /sbin
BINDIR.rc-update= /sbin
BINDIR.start-stop-daemon= /sbin
BINDIR.supervise-daemon= /sbin
BINDIR.rc-status= /bin

# Programs for the service scripts, in /libexec/rc/bin.
PROGS+=		checkpath einfo fstabinfo is_newer_than is_older_than \
		mountinfo rc-depend service_started service_get_value \
		shell_var
SRCS.service_started=	service.c
SRCS.service_get_value=	value.c
.for p in checkpath einfo fstabinfo is_newer_than is_older_than mountinfo \
    rc-depend service_started service_get_value shell_var
BINDIR.${p}=	${RCBIN}
.endfor

# Programs for the service scripts, in /libexec/rc/sbin.
PROGS+=		mark_service_started rc-abort swclock
SRCS.mark_service_started=	mark_service.c
.for p in mark_service_started rc-abort swclock
BINDIR.${p}=	${RCSBIN}
.endfor

.for l in einfon ewarnn ewarn eerrorn eerror ebegin eend ewend eindent \
    eoutdent esyslog eval_ecolors ewaitfile veinfo vewarn vebegin veend \
    vewend veindent veoutdent
LINKS+=		${RCBIN}/einfo ${RCBIN}/${l}
.endfor
LINKS+=		${RCBIN}/mountinfo ${RCBIN}/do_unmount
.for l in starting stopping stopped inactive wasinactive hotplugged \
    started_daemon crashed
LINKS+=		${RCBIN}/service_started ${RCBIN}/service_${l}
.endfor
.for l in service_set_value service_export get_options save_options
LINKS+=		${RCBIN}/service_get_value ${RCBIN}/${l}
.endfor
.for l in starting stopping stopped inactive wasinactive hotplugged \
    failed crashed
LINKS+=		${RCSBIN}/mark_service_started ${RCSBIN}/mark_service_${l}
.endfor

# service(8) is rc-service(8), as on other systems with OpenRC.
SYMLINKS+=	/sbin/rc-service /usr/sbin/service

DPADD+=		${LIBSHARED_OBJDIR}/libshared.a ${LIBRC_OBJDIR}/librc.a \
		${LIBEINFO_OBJDIR}/libeinfo.a ${LIBKVM} ${LIBUTIL}
LDADD+=		-L${LIBSHARED_OBJDIR} -lshared -L${LIBRC_OBJDIR} -lrc \
		-L${LIBEINFO_OBJDIR} -leinfo -lkvm -lutil
LDADD.start-stop-daemon+=	-lpthread
DPADD.start-stop-daemon+=	${LIBPTHREAD}

.include <bsd.prog.mk>
