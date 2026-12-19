#	$NetBSD: Makefile,v 1.5 2022/08/30 13:40:37 riastradh Exp $

.include <bsd.own.mk>

SSHDIST?= ${NETBSDSRCDIR}/crypto/external/bsd/openssh/dist

SUBDIR=	ssh sshd ssh-add ssh-copy-id ssh-keygen ssh-agent scp \
	sftp-server ssh-keysign ssh-keyscan sftp ssh-pkcs11-helper

.PATH: ${SSHDIST}
.MADE: moduli
CONFIGFILES=	ssh_config sshd_config moduli
FILESDIR=	/etc/ssh
FILESMODE=	644
FILESDIR_moduli=/etc
FILESMODE_moduli=444

.if (${USE_PAM} == "no")
# sshd without PAM does not know the UsePAM option: install a copy of
# sshd_config without it.
CONFIGFILES:=		${CONFIGFILES:Nsshd_config} sshd_config.nopam
FILESNAME_sshd_config.nopam=	sshd_config
FILESBUILD_sshd_config.nopam=	yes
CLEANFILES+=		sshd_config.nopam
sshd_config.nopam: sshd_config
	${_MKTARGET_CREATE}
	${TOOL_SED} -e '/^UsePAM /d' < ${.ALLSRC} > ${.TARGET}
.endif

.include <bsd.files.mk>
.include <bsd.subdir.mk>
