#	MINIX: fetch the sources of libxkbcommon.

.if !defined(_XKBCOMMON_FETCH_MK_)
_XKBCOMMON_FETCH_MK_=1

.include <bsd.own.mk>

XKBCOMMONSRC=	${NETBSDSRCDIR}/external/mit/xorg/lib/libxkbcommon
XKBCOMMONDIST=	${XKBCOMMONSRC}/dist

# The sources are not in the tree. fetch.sh gets them. Fetch them while
# make reads the makefiles, because .PATH ignores a directory that does not
# exist yet.
.if !exists(${XKBCOMMONDIST}/configure) && !make(clean) && !make(cleandir)
_XKBCOMMON_FETCH!=	cd ${XKBCOMMONSRC} && ${HOST_SH} ./fetch.sh >&2; echo $$?
.if ${_XKBCOMMON_FETCH} != "0"
.error fetch.sh failed: the libxkbcommon sources are not available
.endif
.endif

.endif
