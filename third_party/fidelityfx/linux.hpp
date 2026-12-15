#pragma once
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <string>
#define __declspec(x)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define FFX_UNUSED(x) ((void)(x))
#define _countof(x) std::size(x)
template<size_t N>
void wcscpy_s(wchar_t (&dest)[N],const wchar_t* src) {
    std::wcsncpy(dest,src,N-1);
    dest[N-1]=0;
}
