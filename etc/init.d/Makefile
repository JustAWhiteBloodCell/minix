# The service scripts of OpenRC (/etc/init.d) and the runlevels of
# MINIX-CS (/etc/runlevels).

.include <bsd.own.mk>

OPENRC_DIST=	${NETBSDSRCDIR}/external/bsd/openrc/dist

FILESDIR=	/etc/init.d
FILESMODE=	${BINMODE}

CONFIGFILES=	cron hostid hostname inetd loopback networking sysctl sysdb \
		sshd syslogd update
.if ${MKZFS:Uno} != "no"
CONFIGFILES+=	zfs
.endif

# Service scripts of OpenRC itself.
.for s in local savecache
CONFIGFILES+=		${s}
FILESBUILD_${s}=	yes
CLEANFILES+=		${s}
${s}: ${OPENRC_DIST}/init.d/${s}.in
	${_MKTARGET_CREATE}
	${TOOL_SED} -e 's,@SBINDIR@,/sbin,g' < ${.ALLSRC} > ${.TARGET}
.endfor

# The runlevels. sysinit is empty: /etc/rc.minix starts the MINIX system
# services (file systems, drivers, lwip) through RS before OpenRC starts.
RUNLEVEL.boot=		hostid hostname loopback sysctl sysdb update
.if ${MKZFS:Uno} != "no"
RUNLEVEL.boot+=		zfs
.endif
RUNLEVEL.default=	syslogd networking inetd sshd cron local
RUNLEVEL.nonetwork=	local
RUNLEVEL.shutdown=	savecache
.for l in boot default nonetwork shutdown
.for s in ${RUNLEVEL.${l}}
CONFIGSYMLINKS+=	/etc/init.d/${s} /etc/runlevels/${l}/${s}
.endfor
.endfor

.include <bsd.prog.mk>
