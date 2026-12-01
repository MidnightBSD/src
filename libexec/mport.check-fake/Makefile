PROG= mport.check-fake

MPORTDIR= ${SRCTOP}/contrib/mport
.PATH: ${MPORTDIR}/libexec/mport.check-fake

CFLAGS+=	-I${MPORTDIR}/libmport -I${MPORTDIR}/external/tllist/ \
		-I${SRCTOP}/contrib/libucl/include \
		-I${SRCTOP}/sys/contrib/zstd/lib

MK_MAN=	no

LIBADD=	mport sqlite3  pthread

.include <bsd.prog.mk>
