# libminc takes the same files from libc on i386 and x86_64. The
# directory variables select the files of each architecture.
.include "${.PARSEDIR}/../i386/Makefile.libc.inc"
