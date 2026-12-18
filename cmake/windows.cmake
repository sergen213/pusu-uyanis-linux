# Windows-only build settings (included from CMakeLists.txt when WIN32). See docs/WINDOWS_PORT.md.
enable_language(RC)
# <windows.h> without min/max macros or rarely used headers; Windows 10 API level.
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
# pusu_windows_app(<target> <description>): icon-free version resource plus the manifest
# (UTF-8 active code page, PerMonitorV2 DPI, long paths, asInvoker).
function(pusu_windows_app target description)
    set(PUSU_WIN_NAME ${target})
    set(PUSU_WIN_DESCRIPTION "${description}")
    set(PUSU_WIN_MANIFEST "${PROJECT_SOURCE_DIR}/packaging/windows/pusu.manifest")
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}.rc")
    configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/app.rc.in" "${rc}" @ONLY)
    target_sources(${target} PRIVATE "${rc}")
endfunction()
