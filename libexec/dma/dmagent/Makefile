
.include <src.opts.mk>

LIBADD=	ssl crypto
CFLAGS+=	-DOPENSSL_API_COMPAT=0x10100000L

PROG=	dma
SRCS=	aliases_parse.y \
	aliases_scan.l \
	base64.c \
	conf.c \
	crypto.c \
	dma.c \
	dns.c \
	local.c \
	mail.c \
	net.c \
	spool.c \
	util.c
MAN8=	dma.8
MLINKS=	dma.8 dma.conf.5
CONFS=	dma.conf
CONFSDIR=	${CONFDIR}/dma
YFLAGS+=	-i
CLEANFILES=	aliases_parse.i
FILES=	auth.conf mailer.conf
FILESDIR=	${SHAREDIR}/examples/dma
.if ${MK_SENDMAIL} == no
CONFGROUPS=	CONFS MAILER
MAILERDIR=	/etc/mail
MAILER=		mailer.conf
.endif

BINMODE=	2555

# OpenSSL's SSL_set_tlsext_host_name() macro casts away const.
CWARNFLAGS.crypto.c+=	-Wno-cast-qual

.include <bsd.compiler.mk>

.if ${COMPILER_TYPE} == gcc
WARNS?=	5
.endif

.include <bsd.prog.mk>
