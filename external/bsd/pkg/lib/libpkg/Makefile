# The library of pkg.

.include <bsd.init.mk>

LIB=		pkg

.PATH:		${PKGDIST}/libpkg

SRCS=		backup_lib.c \
		merge3.c \
		pkg_audit.c \
		pkg_deps.c \
		pkg_repo_meta.c \
		pkg.c \
		pkg_key.c \
		pkgsign.c \
		pkgsign_ecc.c \
		pkgsign_mldsa.c \
		pkgsign_ossl.c \
		clean_cache.c \
		metalog.c \
		pkg_checksum.c \
		pkg_manifest.c \
		pkg_repo_update.c \
		pkgdb_iterator.c \
		lua.c \
		lua_scripts.c \
		scripts.c \
		diff.c \
		packing.c \
		pkg_config.c \
		pkg_event.c \
		pkg_object.c \
		pkg_osvf.c \
		pkg_repo.c \
		pkgdb_query.c \
		dns_utils.c \
		pkg_add.c \
		pkg_create.c \
		pkg_jobs_conflicts.c \
		pkg_ports.c \
		pkg_solve.c \
		pkgdb.c \
		pkg_abi.c \
		pkg_elf.c \
		pkg_abi_macho.c \
		binfmt_macho.c \
		ssh.c \
		pkgbase.c \
		pkg_arch.c \
		pkg_cudf.c \
		pkg_cpe.c \
		pkg_jobs_universe.c \
		pkg_printf.c \
		pkg_status.c \
		plugins.c \
		utils.c \
		fetch.c \
		pkg_sandbox.c \
		pkg_attributes.c \
		pkg_delete.c \
		pkg_jobs.c \
		pkg_jobs_schedule.c \
		pkg_repo_create.c \
		pkg_version.c \
		rcscripts.c \
		flags.c \
		fetch_ssh.c \
		fetch_libfetch.c \
		fetch_file.c \
		triggers.c \
		hash.c \
		yuarel.c \
		json.c \
		sb.c \
		stringset.c

CPPFLAGS+=	${PKG_CPPFLAGS}

.include <bsd.lib.mk>
