PACKAGE=lib${LIB}

LIB=	mport
SRCS=	asset.c bundle_write.c bundle_read.c plist.c color.c create_primative.c db.c \
        util.c error.c \
        info.c install_primative.c instance.c \
		version_cmp.c check_preconditions.c delete_primative.c \
		default_cbs.c  merge_primative.c bundle_read_install_pkg.c \
		update_primative.c bundle_read_update_pkg.c pkgmeta.c pkgmeta_sort.c \
    	fetch.c index.c index_depends.c install.c clean.c setting.c  \
   		stats.c update.c upgrade.c verify.c lock.c mkdir.c import_export.c \
   		annotation.c autoremove.c audit.c ping.c message.c service.c list.c \
		query.c lua.c lua_scripts.c triggers.c age.c mtree.c shlib.c ports.c abi.c \
		config.c config_merge.c system_upgrade.c
INCS=	mport.h

CFLAGS+=	-I${.CURDIR} -I ../external/tllist/ -I ../external/lua/src/ -I/usr/include/private/ucl -I/usr/include/ucl -I/usr/include/private/zstd
# sandboxed Lua scripts and triggers enter capability mode where available
.if exists(/usr/include/sys/capsicum.h)
CFLAGS+=	-DHAVE_CAPSICUM
.endif
SHLIB_MAJOR=	2
MAN=	mport.3

WARNS=	3

MK_PROFILE=no

LIBADD=	md crypto archive lzma z elf fetch sqlite3 ucl pthread util zstd

LDFLAGS+=	-lmd -lcrypto -larchive -llzma -lz -lelf -lfetch -lsqlite3 -lpthread -lprivateucl -lutil -lprivatezstd -l:liblua.a -L ${.CURDIR}/../liblua

.include "${.CURDIR}/../mk/sanitize.mk"

.include <bsd.lib.mk>
