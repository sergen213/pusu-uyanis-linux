#pragma once
// MinGW-w64 counterpart of linux.hpp: the Windows toolchain provides __declspec, _countof and wcscpy_s, but the
// SDK sources rely on MSVC pulling these C headers in implicitly.
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <string>
#define FFX_UNUSED(x) ((void)(x))
