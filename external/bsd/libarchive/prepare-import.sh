#!/bin/sh
#
# Prepare a new release of libarchive for the import. Extract the archive,
# rename the directory libarchive-X.Y.Z to dist and run this script. It keeps
# only the files that MINIX builds.
#
# Then do these steps by hand:
# - Compare the version and the options of include/config_minix.h with the
#   output of the configure script of the release.
# - Compare the SRCS and MAN lists in lib/libarchive/Makefile with
#   Makefile.am of the release, and update the set lists.
# - Give the functions be32dec and le32dec in
#   dist/libarchive/archive_read_support_format_cpio.c the prefix cpio_:
#   <sys/endian.h> of MINIX has functions with the same names.

set -e

cd dist

rm -rf build contrib doc examples cat unzip test_utils */test
rm -f INSTALL Makefile.am Makefile.in aclocal.m4 config.h.in configure
rm -f configure.ac CMakeLists.txt CTestConfig.cmake SECURITY.md
rm -f */CMakeLists.txt */config_freebsd.h */*windows* */*.rc */*.manifest
rm -f libarchive/archive_disk_acl_*.c libarchive/archive_entry_copy_bhfi.c
