#ifndef VO4_PACKAGE_BUILD_H
#define VO4_PACKAGE_BUILD_H

#include <wchar.h>

int vo4_build_package(int (*build_executable)(const wchar_t *, const wchar_t *));

#endif
