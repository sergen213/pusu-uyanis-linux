# Windows-only build settings (included from CMakeLists.txt when WIN32). See docs/WINDOWS_PORT.md.
enable_language(RC)
# <windows.h> without min/max macros or rarely used headers; Windows 10 API level.
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
# Reproducible PE files: no link time stamp in the headers.
add_link_options(-Wl,--no-insert-timestamp)
# The exe icon: the packaged 256 px game icon (packaging/art/pusu.png) at the sizes Explorer uses.
find_program(PUSU_MAGICK NAMES magick REQUIRED)
set(PUSU_WIN_ICON "${CMAKE_BINARY_DIR}/pusu.ico")
add_custom_command(OUTPUT "${PUSU_WIN_ICON}"
    COMMAND "${PUSU_MAGICK}" "${PROJECT_SOURCE_DIR}/packaging/art/pusu.png" -background none
        -define icon:auto-resize=256,64,48,32,24,16 "${PUSU_WIN_ICON}"
    DEPENDS "${PROJECT_SOURCE_DIR}/packaging/art/pusu.png" VERBATIM)
add_custom_target(pusu_windows_icon DEPENDS "${PUSU_WIN_ICON}")
# pusu_windows_app(<target> <description>): icon and version resource plus the manifest
# (UTF-8 active code page, PerMonitorV2 DPI, long paths, asInvoker).
function(pusu_windows_app target description)
    set(PUSU_WIN_NAME ${target})
    set(PUSU_WIN_DESCRIPTION "${description}")
    set(PUSU_WIN_MANIFEST "${PROJECT_SOURCE_DIR}/packaging/windows/pusu.manifest")
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}.rc")
    configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/app.rc.in" "${rc}" @ONLY)
    set_source_files_properties("${rc}" PROPERTIES OBJECT_DEPENDS "${PUSU_WIN_ICON}")
    target_sources(${target} PRIVATE "${rc}")
    add_dependencies(${target} pusu_windows_icon)
endfunction()
