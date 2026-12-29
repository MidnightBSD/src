
.include <src.opts.mk>
.include "${SRCTOP}/secure/ssh.mk"

PROG=	scp
SRCS=	scp.c sftp-common.c sftp-client.c sftp-glob.c progressmeter.c
PACKAGE=	ssh
CFLAGS+=	-I${SSHDIR}/openbsd-compat/include

LIBADD=	ssh

.include <bsd.prog.mk>

.PATH:	${SSHDIR}
