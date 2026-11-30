# Shared by every program under rescue/: same sources as the regular tool,
# linked statically and installed in /rescue.

MPORTDIR=	${.CURDIR}/../..

BINDIR?=	/rescue
MAN=

CFLAGS+=	-I${MPORTDIR}/libmport -I${MPORTDIR}/external/tllist \
		-I/usr/include/private/zstd -I/usr/include/private/ucl
CFLAGS+=	-Werror

WITH_STATIC=	yes
.include "${MPORTDIR}/mk/static.mk"
