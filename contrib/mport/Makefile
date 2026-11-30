SUBDIR=	liblua \
	libmport \
	mport \
	libexec

# statically linked copies of the repair tools, installed in /rescue
.if !defined(WITHOUT_RESCUE)
SUBDIR+=	rescue
.endif

SUBDIR+=	tests

.include <bsd.subdir.mk>
