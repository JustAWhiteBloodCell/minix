# pkg(8) is a static program: it must also run when an update of the shared
# libraries stops before its end.

.include "../Makefile.inc"

PROG=		pkg
BINDIR=		/usr/sbin
LDSTATIC=	-static

.PATH:		${PKGDIST}/src ${PKGDIST}/docs

SRCS=		add.c \
		alias.c \
		annotate.c \
		audit.c \
		autoremove.c \
		check.c \
		checksum.c \
		clean.c \
		config.c \
		create.c \
		delete.c \
		event.c \
		fetch.c \
		globals.c \
		info.c \
		install.c \
		key.c \
		lock.c \
		main.c \
		plugins.c \
		query.c \
		register.c \
		repo.c \
		repositories.c \
		rquery.c \
		rwhich.c \
		search.c \
		set.c \
		shell.c \
		shlib.c \
		ssh.c \
		stats.c \
		triggers.c \
		unregister.c \
		update.c \
		updating.c \
		upgrade.c \
		utils.c \
		version.c \
		which.c

# The repository of MINIX-CS and the keys that sign its catalogues.
.PATH:		${.CURDIR}/../etc ${.CURDIR}/../etc/keys/trusted
FILES=		MINIX-CS.conf minix-cs-daily
FILESDIR_MINIX-CS.conf=	/etc/pkg
FILESDIR_minix-cs-daily=	/usr/share/keys/pkg/trusted

MAN=		pkg-add.8 \
		pkg-alias.8 \
		pkg-annotate.8 \
		pkg-audit.8 \
		pkg-autoremove.8 \
		pkg-check.8 \
		pkg-checksum.8 \
		pkg-clean.8 \
		pkg-config.8 \
		pkg-create.8 \
		pkg-delete.8 \
		pkg-fetch.8 \
		pkg-help.8 \
		pkg-info.8 \
		pkg-install.8 \
		pkg-key.8 \
		pkg-keywords.5 \
		pkg-lock.8 \
		pkg-lua-script.5 \
		pkg-plugins.8 \
		pkg-query.8 \
		pkg-register.8 \
		pkg-repo.8 \
		pkg-repositories.8 \
		pkg-repository.5 \
		pkg-rquery.8 \
		pkg-rwhich.8 \
		pkg-script.5 \
		pkg-search.8 \
		pkg-set.8 \
		pkg-shell.8 \
		pkg-shlib.8 \
		pkg-ssh.8 \
		pkg-stats.8 \
		pkg-triggers.5 \
		pkg-triggers.8 \
		pkg-unregister.8 \
		pkg-update.8 \
		pkg-updating.8 \
		pkg-upgrade.8 \
		pkg-version.8 \
		pkg-which.8 \
		pkg.8 \
		pkg.conf.5

CPPFLAGS+=	${PKG_CPPFLAGS} -DGITHASH=\"\"

# The libraries call each other, thus the linker reads them as a group.
PKGLIBS=	compat blake2 der ecc fetch linenoise lua picosat repo_binary \
		sqlite ucl yxml
.for l in ${PKGLIBS}
PKGLIBDIR.${l}!=	cd ${PKGSRCDIR}/lib/lib${l} && ${PRINTOBJDIR}
DPADD+=		${PKGLIBDIR.${l}}/libpkg_${l}.a
PKGLIBFILES+=	${PKGLIBDIR.${l}}/libpkg_${l}.a
.endfor
PKGLIBDIR!=	cd ${PKGSRCDIR}/lib/libpkg && ${PRINTOBJDIR}
DPADD+=		${PKGLIBDIR}/libpkg.a

LDADD+=		-Wl,--start-group ${PKGLIBDIR}/libpkg.a ${PKGLIBFILES} \
		-Wl,--end-group
LDADD+=		-larchive -lzstd -llzma -lbz2 -lz -lssl -lcrypto -lelf -lm \
		-lpthread
DPADD+=		${LIBARCHIVE} ${LIBZSTD} ${LIBLZMA} ${LIBBZ2} ${LIBZ} \
		${LIBSSL} ${LIBCRYPTO} ${LIBELF} ${LIBM} ${LIBPTHREAD}

.include <bsd.prog.mk>
