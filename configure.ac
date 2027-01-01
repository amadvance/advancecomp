dnl Process this file with autoconf to produce a configure script.
AC_PREREQ([2.65])
dnl Get version number from git
m4_define([git_revision], m4_esyscmd_s([./autover.sh]))
AC_INIT([AdvanceCOMP], [git_revision], [], [], [http://www.advancemame.it])
AM_INIT_AUTOMAKE([foreign no-dependencies subdir-objects])
AC_CONFIG_SRCDIR([rezip.cc])
AC_CONFIG_HEADERS([config.h])
AC_CANONICAL_HOST

dnl Select the CPU options only if the user did not provide the flags.
dnl Check it before AC_PROG_CC, that always sets them.
AS_IF([test -z "${CFLAGS+set}${CXXFLAGS+set}"], [ac_auto_cflags=yes], [ac_auto_cflags=no])

dnl Checks for programs.
AC_USE_SYSTEM_EXTENSIONS
AC_PROG_CC
AC_PROG_CXX
AC_PROG_INSTALL
AC_PROG_AWK
AC_CHECK_PROGS(TAR, tar)
AC_CHECK_PROGS(GZIP, gzip)
AC_CHECK_PROGS(GROFF, groff)
AC_CHECK_PROGS(COL, col)
AC_CHECK_PROG([VALGRIND],[valgrind],[valgrind --leak-check=full --track-fds=yes --error-exitcode=1],[])
AC_CHECK_PROG([WINE],[wine64],[wine64],[])
AC_CHECK_PROG([ADVD2],[advd2],[advd2],[])
AM_CONDITIONAL(HAVE_ADVD2, [test x"$ADVD2" != x])

dnl Checks for libraries.
AC_SYS_LARGEFILE
AC_CHECK_LIB([z], [adler32], [], [AC_MSG_ERROR([the libz library is missing])])

dnl Checks for header files.
AC_HEADER_SYS_WAIT
AC_CHECK_HEADERS([dirent.h unistd.h getopt.h utime.h stdarg.h varargs.h stdint.h])
AC_CHECK_HEADERS([sys/types.h sys/stat.h sys/time.h sys/utime.h])

dnl Use the system iconv for file names in non-UTF-8 locales when available.
AC_LANG_PUSH([C++])
AC_LINK_IFELSE([AC_LANG_PROGRAM([[
#include <langinfo.h>
#include <iconv.h>
]], [[
	iconv_t cd = iconv_open("UTF-8", nl_langinfo(CODESET));
	char *in = 0, *out = 0;
	size_t left = 0, space = 0;
	iconv(cd, &in, &left, &out, &space);
	iconv_close(cd);
]])], [AC_DEFINE([HAVE_NAME_ICONV], [1], [Use iconv for ZIP file names])])
AC_LANG_POP([C++])

dnl Checks for typedefs, structures, and compiler characteristics.
AC_C_INLINE

dnl Enable the warnings
AC_CHECK_CC_OPT([-Wall], [CFLAGS="$CFLAGS -Wall"], [])
AC_CHECK_CXX_OPT([-Wall], [CXXFLAGS="$CXXFLAGS -Wall"], [])

dnl Optimize at -O3
AC_CHECK_CC_OPT([-O3], [CFLAGS="$CFLAGS -O3"], [])
AC_CHECK_CXX_OPT([-O3], [CXXFLAGS="$CXXFLAGS -O3"], [])

dnl Enable NEON on 32 bit ARM if this CPU has it, as compilers like the one of
dnl Raspbian target ARMv6 by default. A 64 bit kernel may report it as asimd.
dnl The programs then require a CPU with NEON. Set CFLAGS to avoid it.
AS_IF([test $ac_auto_cflags = yes && test "x$cross_compiling" != xyes \
	&& grep -E "^Features.* (neon|asimd)( |$)" /proc/cpuinfo >/dev/null 2>&1], [
	AC_MSG_CHECKING([whether ${CC} targets 32 bit ARM without NEON])
	AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[
#if !defined(__arm__) || defined(__ARM_NEON) || defined(__ARM_NEON__)
#error NEON is not missing
#endif
]], [])], [ac_missing_neon=yes], [ac_missing_neon=no])
	AC_MSG_RESULT([$ac_missing_neon])
	AS_IF([test $ac_missing_neon = yes], [
		AC_CHECK_CC_OPT([-march=armv7-a -mfpu=neon], [CFLAGS="$CFLAGS -march=armv7-a -mfpu=neon"], [])
		AC_CHECK_CXX_OPT([-march=armv7-a -mfpu=neon], [CXXFLAGS="$CXXFLAGS -march=armv7-a -mfpu=neon"], [])
	])
])

dnl Checks for library functions.
AC_CHECK_FUNCS([getopt getopt_long snprintf vsnprintf utimensat fchmod fchown])
AC_CHECK_MEMBERS([struct stat.st_mtim])

AC_ARG_ENABLE(
	bzip2,
	[  --enable-bzip2       Support reading of the ZIP bzip2 compression],
	[AS_IF([test "x$enableval" != xno], [
		AC_DEFINE(USE_BZIP2,1,[Support reading of the ZIP bzip2 compression])
		AC_CHECK_LIB([bz2], [BZ2_bzBuffToBuffDecompress], [], [AC_MSG_ERROR([the libbz2 library is missing])])
	])]
)

dnl Checks for test environment
AS_CASE([$host], [*-*-mingw*], [TESTENV="$WINE"], [])

AC_ARG_ENABLE([valgrind],
	[AS_HELP_STRING([--enable-valgrind],[enable the use of valgrind in testing])],
	[AS_IF([test "x$enableval" != xno], [
		TESTENV="$VALGRIND"
		CFLAGS="$CFLAGS -DCHECKER"
		CXXFLAGS="$CXXFLAGS -DCHECKER"
	])],
	[])

AC_ARG_ENABLE([debug],
	[AS_HELP_STRING([--enable-debug],[enable debugging])],
	[AS_IF([test "x$enableval" != xno], [
		CFLAGS="-Og -g -Wall -Wextra"
		CXXFLAGS="-Og -g -Wall -Wextra"
	])],
	[])

dnl Configure the library
CFLAGS="$CFLAGS -DUSE_ERROR_SILENT -DUSE_COMPRESS"
CXXFLAGS="$CXXFLAGS -DUSE_ERROR_SILENT -DUSE_COMPRESS"

AC_ARG_VAR([TESTENV], [Test environment])
AC_CONFIG_FILES([Makefile])
AC_OUTPUT

