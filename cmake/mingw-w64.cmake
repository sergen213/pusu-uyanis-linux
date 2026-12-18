# Windows x64 cross build: MinGW-w64 GCC (UCRT) against the hash-pinned prefix from
# packaging/windows/sysroot.sh (MSYS2 UCRT64 packages in ucrt64/, our own builds in pusu/).
#   PUSU_W64_ROOT (-D or environment): that prefix. pkg-config splits paths on ':', so it must be free of
#   ':' and spaces; point it at a symlink such as ~/.cache/pusu-w64 -> <worktree>/.work/w64.
# Host tools (glslangValidator, dxc, Python 3) come from the build machine.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
if(NOT PUSU_W64_ROOT)
    if(DEFINED ENV{PUSU_W64_ROOT})
        set(PUSU_W64_ROOT "$ENV{PUSU_W64_ROOT}")
    else()
        set(PUSU_W64_ROOT "$ENV{HOME}/.cache/pusu-w64")
    endif()
endif()
if(PUSU_W64_ROOT MATCHES "[: ]" OR NOT IS_DIRECTORY "${PUSU_W64_ROOT}/ucrt64")
    message(FATAL_ERROR "PUSU_W64_ROOT='${PUSU_W64_ROOT}' must be a ':'/space-free prefix made by packaging/windows/sysroot.sh")
endif()
set(ENV{PUSU_W64_ROOT} "${PUSU_W64_ROOT}") # try_compile re-reads this file without the cache
set(CMAKE_FIND_ROOT_PATH "${PUSU_W64_ROOT}/pusu" "${PUSU_W64_ROOT}/ucrt64" /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# .pc files carry prefix=/ucrt64 (MSYS2) or prefix=/pusu (ours); the sysroot turns both into real paths.
set(ENV{PKG_CONFIG_LIBDIR} "${PUSU_W64_ROOT}/pusu/lib/pkgconfig:${PUSU_W64_ROOT}/ucrt64/lib/pkgconfig:${PUSU_W64_ROOT}/ucrt64/share/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${PUSU_W64_ROOT}")
set(ENV{PKG_CONFIG_PATH} "")
set(CMAKE_CROSSCOMPILING_EMULATOR wine CACHE STRING "Runs cross-built checks")
# libstdc++/libgcc go into each binary; libwinpthread-1.dll is bundled because the MSYS2 DLLs need it anyway.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libgcc -static-libstdc++")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static-libgcc -static-libstdc++")
