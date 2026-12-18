#	MINIX: common settings of libxkbcommon and libxkbcommon-x11.

.include <bsd.own.mk>

.include "${.PARSEDIR}/fetch.mk"

# config.h comes from a configure run of libxkbcommon on MINIX-CS. It does
# not define _POSIX_SOURCE: that hides the BSD functions of libc.
CPPFLAGS+=	-include ${XKBCOMMONSRC}/config.h
CPPFLAGS+=	-I${XKBCOMMONDIST} -I${XKBCOMMONDIST}/src \
		-I${XKBCOMMONDIST}/src/xkbcomp
CPPFLAGS+=	-DDFLT_XKB_CONFIG_ROOT=\"${X11LIBDIR}/xkb\" \
		-DXLOCALEDIR=\"${X11LIBDIR}/locale\"

INCSDIR=	${X11INCDIR}/xkbcommon
.PATH:	${XKBCOMMONDIST}/xkbcommon ${XKBCOMMONDIST}

PKGDIST.${PKGCONFIG}=		${XKBCOMMONDIST}
PKGCONFIG_VERSION.${PKGCONFIG}=	0.5.0

SHLIB_MAJOR=	0
SHLIB_MINOR=	0

LDFLAGS+=	-Wl,--version-script=${XKBCOMMONDIST}/${PKGCONFIG}.map

NOLINT=		# defined
WARNS=		0

.include <bsd.x11.mk>
.include <bsd.lib.mk>
