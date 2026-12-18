#	MINIX: the sources of xcb-util are not in the tree. fetch.sh gets
#	them. Fetch them while make reads the makefiles, because .PATH
#	ignores a directory that does not exist yet.

XCBUTILSRC=	${NETBSDSRCDIR}/external/mit/xorg/lib/xcb-util
XCBUTILDIST=	${XCBUTILSRC}/dist

.if !exists(${XCBUTILDIST}/wm/configure) && !make(clean) && !make(cleandir)
_XCBUTIL_FETCH!=	cd ${XCBUTILSRC} && ${HOST_SH} ./fetch.sh >&2; echo $$?
.if ${_XCBUTIL_FETCH} != "0"
.error fetch.sh failed: the xcb-util sources are not available
.endif
.endif
