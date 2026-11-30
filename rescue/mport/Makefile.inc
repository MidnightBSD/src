# Shared by the static mport tools: the sources of the regular tools in
# usr.sbin/mport and libexec/mport.*, linked statically against libmport.a
# and installed in /rescue.  src.libnames.mk adds the libraries libmport
# depends on when NO_SHARED is set.

PACKAGE=	rescue
BINDIR?=	/rescue
MAN=
MK_SSP=		no
# Static-PIE is not supported.
MK_PIE=		no
NO_SHARED=	yes

MPORTDIR=	${SRCTOP}/contrib/mport

CFLAGS+=	-I${MPORTDIR}/libmport -I${MPORTDIR}/external/tllist \
		-I${SRCTOP}/contrib/libucl/include \
		-I${SRCTOP}/sys/contrib/zstd/lib

LIBADD+=	mport pthread
