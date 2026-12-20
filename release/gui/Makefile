# SPDX-License-Identifier: BSD-2-Clause
# Optional live media only. Do not add to buildworld.
PYTHON?=	/usr/local/bin/python3
APP=		/usr/local/libexec/midnightbsd-install
FILES=		installer.py target.py storage.py style.css moon.svg

all:
	@cd ${.CURDIR} && ${PYTHON} -B -c 'import ast, pathlib; [ast.parse(p.read_text()) for p in pathlib.Path(".").glob("*.py")]'

install:
	@test -n "${DESTDIR}" && test "${DESTDIR}" != / && test -d "${DESTDIR}/etc"
	install -d ${DESTDIR}${APP} ${DESTDIR}/usr/local/sbin ${DESTDIR}/usr/local/share/applications
	cd ${.CURDIR} && install -m 0444 ${FILES} ${DESTDIR}${APP}/
	install -m 0555 ${.CURDIR}/midnightbsd-install ${DESTDIR}/usr/local/sbin/
	install -m 0444 ${.CURDIR}/midnightbsd-install.desktop ${DESTDIR}/usr/local/share/applications/

test:
	cd ${.CURDIR} && ${PYTHON} -B -m unittest discover -v
	cd ${.CURDIR} && sh live-test.sh

.PHONY: all install test
