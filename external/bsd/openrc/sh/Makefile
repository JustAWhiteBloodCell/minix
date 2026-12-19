# The shell code of OpenRC (/libexec/rc/sh) and its version file.

.include "../Makefile.inc"

.PATH:		${DIST}/sh ${OPENRC_INCLUDE}

SHDIR=		${OPENRC_LIBEXECDIR}/sh

FILES=		rc-functions.sh runit.sh s6.sh start-stop-daemon.sh \
		supervise-daemon.sh functions.sh version
FILESDIR=	${SHDIR}
FILESDIR_version= ${OPENRC_LIBEXECDIR}
FILESBUILD_functions.sh= yes

SCRIPTS=	gendepends.sh openrc-run.sh init.sh
SCRIPTSDIR=	${SHDIR}
.for s in ${SCRIPTS}
SCRIPTSNAME_${s}= ${s}
.endfor

SUBST=		-e 's,@SHELL@,/bin/sh,g' \
		-e 's,@LIBEXECDIR@,${OPENRC_LIBEXECDIR},g' \
		-e 's,@BINDIR@,/bin,g' \
		-e 's,@SBINDIR@,/sbin,g' \
		-e 's,@SYSCONFDIR@,/etc,g' \
		-e 's,@LOCAL_PREFIX@,/usr/pkg,g'

.for f in functions.sh gendepends.sh openrc-run.sh
${f}: ${f}.in
	${_MKTARGET_CREATE}
	${TOOL_SED} ${SUBST} < ${.ALLSRC} > ${.TARGET}
.endfor
init.sh: ${.CURDIR}/init.sh.MINIX.in
	${_MKTARGET_CREATE}
	${TOOL_SED} ${SUBST} < ${.ALLSRC} > ${.TARGET}

CLEANFILES+=	functions.sh gendepends.sh openrc-run.sh init.sh

.include <bsd.prog.mk>
