# Makefile for commands.

.include <bsd.own.mk>

SUBDIR=	apm at backup \
	cawf cdprobe \
	cleantmp \
	compress crc cron crontab \
	DESCRIBE devmand devsize \
	dhrystone \
	eject \
	fix format fsck.mfs \
	gcov-pull \
	ifdef \
	intr isoread \
	loadkeys loadramdisk look lp \
	lpd lsblk lspci mail MAKEDEV \
	minix-install minix-service minix-update mount mt netconf \
	prep printroot rootprobe \
	profile progressbar \
	ramdisk rawspeed readclock \
	remsync \
	rotate setup \
	slip spell sprofalyze sprofdiff srccrc \
	svrctl synctree sysenv \
	term termcap tget \
	truncate umount \
	update version vol \
	writeisofs fetch \
	zmodem pkgin_cd pkgin_all pkgin_sets \
	worldstone updateboot update_asr update_bootcfg \
	atnormalize dosread fdisk loadfont \
	autopart part partition playwave  \
	recwave repartition screendump

# swifi injects faults into the i386 code of a process: it decodes i386
# instructions only.
.if ${MACHINE_ARCH} == "i386"
SUBDIR+=	swifi
.endif

.include <bsd.subdir.mk>
