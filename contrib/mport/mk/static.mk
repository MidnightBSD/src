# Statically linked builds of the mport tools.
#
# Usage (from a program Makefile, before <bsd.prog.mk>):
#	WITH_STATIC=	yes
#	.include "path/to/mk/static.mk"
#
# The dynamic tools link only -lmport and pick the rest up through
# libmport.so's own dependencies.  A static link gets nothing for free, so
# this names libmport.a, the bundled Lua and every base library they pull in.
# All of them ship a .a in base; nothing here needs a port.
#
# rescue/ uses this to build the copies installed in /rescue, which have to
# run with /usr unmounted or the shared libraries broken.

.if defined(WITH_STATIC)
MPORT_TOP:=	${.PARSEDIR}/..

# bsd.prog.mk turns this into -static and switches PIE off (no static PIE)
NO_SHARED=	yes

MPORT_STATIC_LIBS=	${MPORT_TOP}/libmport/libmport.a \
			${MPORT_TOP}/liblua/liblua.a

DPADD+=		${MPORT_STATIC_LIBS}
LDADD+=		${MPORT_STATIC_LIBS} \
		-larchive -lfetch -lsqlite3 -lprivateucl -lprivatezstd \
		-lelf -llzma -lbz2 -lz -lssl -lcrypto -lmd -lutil -lm -lpthread
.endif
