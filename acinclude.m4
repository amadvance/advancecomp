dnl Checks if the C compiler supports an option
dnl AC_CHECK_CC_OPT(OPTION, [ACTION-IF-SUPPORTED], [ACTION-IF-NOT-SUPPORTED])
AC_DEFUN([AC_CHECK_CC_OPT],
[
AC_MSG_CHECKING([whether ${CC} accepts $1])
ac_check_cc_opt_saved="$CFLAGS"
CFLAGS="$CFLAGS $1"
AC_LANG_PUSH([C])
AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [])], [ac_check_cc_opt_result=yes], [ac_check_cc_opt_result=no])
AC_LANG_POP([C])
CFLAGS="$ac_check_cc_opt_saved"
AC_MSG_RESULT([$ac_check_cc_opt_result])
AS_IF([test "x$ac_check_cc_opt_result" = xyes], [$2], [$3])
])

dnl Checks if the C++ compiler supports an option
dnl AC_CHECK_CXX_OPT(OPTION, [ACTION-IF-SUPPORTED], [ACTION-IF-NOT-SUPPORTED])
AC_DEFUN([AC_CHECK_CXX_OPT],
[
AC_MSG_CHECKING([whether ${CXX} accepts $1])
ac_check_cxx_opt_saved="$CXXFLAGS"
CXXFLAGS="$CXXFLAGS $1"
AC_LANG_PUSH([C++])
AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [])], [ac_check_cxx_opt_result=yes], [ac_check_cxx_opt_result=no])
AC_LANG_POP([C++])
CXXFLAGS="$ac_check_cxx_opt_saved"
AC_MSG_RESULT([$ac_check_cxx_opt_result])
AS_IF([test "x$ac_check_cxx_opt_result" = xyes], [$2], [$3])
])
