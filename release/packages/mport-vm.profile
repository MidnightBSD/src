# Groups exercised by the amd64 UFS multi-user VM smoke test.
clibs
runtime clibs
rc runtime
rescue
kernel runtime
bootloader
libcasper runtime
libsqlite3 clibs
openssl runtime
libbz2 clibs
liblzma runtime
libarchive runtime openssl libbz2 liblzma
fetch runtime openssl
libucl clibs
libmport runtime openssl libarchive liblzma fetch libsqlite3 libucl
utilities runtime libsqlite3 libmport
geom runtime
ufs runtime
newsyslog runtime
syslogd runtime libcasper
acct runtime
ipfw runtime
