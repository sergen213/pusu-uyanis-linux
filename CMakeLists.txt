cmake_minimum_required(VERSION 3.20)
project(pusu_linux VERSION 0.3.0 LANGUAGES CXX)
# The version the game reports and the updater compares. Update checks build a second
# copy with a higher value to stand in for the next release.
set(PUSU_VERSION "${PROJECT_VERSION}" CACHE STRING "Version reported by the game and updater")
if(WIN32)
    include(cmake/windows.cmake)
endif()

find_package(PkgConfig REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(ARCHIVE REQUIRED IMPORTED_TARGET libarchive)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
if(NOT WIN32) # Windows has no GTK launcher/installer (docs/WINDOWS_PORT.md).
pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk+-3.0)
endif()
pkg_check_modules(JSON REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.85)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)

add_library(pusu_core STATIC src/assets.cpp src/script_vm.cpp src/resources.cpp)
target_compile_features(pusu_core PUBLIC cxx_std_20)
target_include_directories(pusu_core PUBLIC src)
target_link_libraries(pusu_core PUBLIC OpenSSL::Crypto ZLIB::ZLIB)

add_library(pusu_settings STATIC src/settings.cpp src/settings_saver.cpp)
target_compile_features(pusu_settings PUBLIC cxx_std_20)
target_link_libraries(pusu_settings PUBLIC Threads::Threads)
target_include_directories(pusu_settings PUBLIC src)
if(WIN32) # Win32 replacements for the POSIX file, folder and process calls (src/platform.hpp).
    add_library(pusu_platform STATIC src/platform_win32.cpp)
    target_compile_features(pusu_platform PUBLIC cxx_std_20)
    target_include_directories(pusu_platform PUBLIC src)
    target_link_libraries(pusu_platform PUBLIC shell32 ole32)
    target_link_libraries(pusu_core PUBLIC pusu_platform)
    target_link_libraries(pusu_settings PUBLIC pusu_platform)
endif()

find_package(OpenGL REQUIRED)
find_package(GLEW REQUIRED)
find_package(Vulkan REQUIRED)
find_program(PUSU_GLSLANG NAMES glslangValidator glslang REQUIRED)
find_path(PUSU_SQUISH_INCLUDE squish.h REQUIRED)
find_library(PUSU_SQUISH_LIBRARY NAMES squish REQUIRED)
add_library(pusu_squish SHARED IMPORTED)
set_target_properties(pusu_squish PROPERTIES IMPORTED_LOCATION "${PUSU_SQUISH_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${PUSU_SQUISH_INCLUDE}")
if(WIN32)
    set_target_properties(pusu_squish PROPERTIES IMPORTED_IMPLIB "${PUSU_SQUISH_LIBRARY}")
endif()

# Actual build-time SPIR-V, embedded into the ELF; no runtime compiler/source lookup.
set(PUSU_SHADER_SOURCE "${CMAKE_SOURCE_DIR}/src/shaders/vulkan")
set(PUSU_SHADER_BINARY "${CMAKE_BINARY_DIR}/generated/vulkan")
file(MAKE_DIRECTORY "${PUSU_SHADER_BINARY}")
function(pusu_shader name source stage)
    set(dependencies "${PUSU_SHADER_SOURCE}/${source}")
    if(source MATCHES "^material\\.")
        list(APPEND dependencies "${PUSU_SHADER_SOURCE}/material_eval.glsl")
    endif()
    if(name MATCHES "^material_physical")
        list(APPEND dependencies "${PUSU_SHADER_SOURCE}/physical_direct.glsl"
             "${PUSU_SHADER_SOURCE}/transport.glsl" "${PUSU_SHADER_SOURCE}/physical_surface.glsl"
             "${PUSU_SHADER_SOURCE}/baked_light.glsl")
    endif()
    if(name MATCHES "^material_(physical|ray)")
        list(APPEND dependencies "${PUSU_SHADER_SOURCE}/ray_query.glsl")
    endif()
    if(name MATCHES "^water_(ray_)?fragment")
        list(APPEND dependencies "${PUSU_SHADER_SOURCE}/water.glsl" "${PUSU_SHADER_SOURCE}/ray_query.glsl")
    endif()
    add_custom_command(OUTPUT "${PUSU_SHADER_BINARY}/${name}.spv"
        COMMAND "${PUSU_GLSLANG}" -V --target-env vulkan1.2 -S "${stage}"
            "-I${PUSU_SHADER_SOURCE}" ${ARGN}
            -o "${PUSU_SHADER_BINARY}/${name}.spv" "${PUSU_SHADER_SOURCE}/${source}"
        DEPENDS ${dependencies}
        VERBATIM)
endfunction()
pusu_shader(material_vertex material.vert vert)
pusu_shader(material_fragment material.frag frag)
pusu_shader(material_ray_fragment material.frag frag -DPUSU_RAY_QUERY=1)
pusu_shader(material_physical_fragment material.frag frag -DPUSU_RAY_QUERY=1 -DPUSU_PHYSICAL=1)
pusu_shader(material_physical_opaque material.frag frag -DPUSU_RAY_QUERY=1 -DPUSU_PHYSICAL=1 -DPUSU_EARLY=1)
pusu_shader(material_physical_guide material.frag frag -DPUSU_RAY_QUERY=1 -DPUSU_PHYSICAL=1 -DPUSU_EARLY=1 -DPUSU_GUIDE=1)
pusu_shader(fsr_inputs_vertex material.vert vert -DPUSU_FSR_INPUTS=1)
pusu_shader(fsr_inputs_fragment material.frag frag -DPUSU_FSR_INPUTS=1)
pusu_shader(fullscreen_vertex fullscreen.vert vert)
pusu_shader(post_fragment post.frag frag)
pusu_shader(history_fragment history.frag frag)
set(PUSU_SHADER_NAMES material_vertex material_fragment material_ray_fragment material_physical_fragment
    material_physical_opaque material_physical_guide
    fsr_inputs_vertex fsr_inputs_fragment fullscreen_vertex post_fragment history_fragment)
set(PUSU_SHADER_INPUTS)
set(PUSU_SHADER_ARGUMENTS)
foreach(shader IN LISTS PUSU_SHADER_NAMES)
    string(TOUPPER "${shader}" variable)
    list(APPEND PUSU_SHADER_INPUTS "${PUSU_SHADER_BINARY}/${shader}.spv")
    list(APPEND PUSU_SHADER_ARGUMENTS "-D${variable}=${PUSU_SHADER_BINARY}/${shader}.spv")
endforeach()
add_custom_command(OUTPUT "${PUSU_SHADER_BINARY}/renderer_vulkan_shaders.hpp"
    COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${PUSU_SHADER_BINARY}/renderer_vulkan_shaders.hpp"
        ${PUSU_SHADER_ARGUMENTS} -P "${CMAKE_SOURCE_DIR}/cmake/embed_spirv.cmake"
    DEPENDS ${PUSU_SHADER_INPUTS} "${CMAKE_SOURCE_DIR}/cmake/embed_spirv.cmake"
    VERBATIM)
# Enhanced water (src/renderer_vulkan_water.cpp) owns a separate shader set and embedded header.
pusu_shader(water_fragment material.frag frag -DPUSU_WATER=1)
pusu_shader(water_ray_fragment material.frag frag -DPUSU_WATER=1 -DPUSU_RAY_QUERY=1)
pusu_shader(water_copy_fragment water_copy.frag frag)
pusu_shader(water_copy_msaa_fragment water_copy.frag frag -DPUSU_WATER_MSAA=1)
pusu_shader(water_caustics_vertex water_caustics.vert vert)
pusu_shader(water_caustics_fragment water_caustics.frag frag)
pusu_shader(water_field_compute water_field.comp comp)
pusu_shader(water_noise_fragment water_noise.frag frag)
set(PUSU_WATER_SHADER_INPUTS)
set(PUSU_WATER_SHADER_ARGUMENTS)
set(PUSU_WATER_SHADER_NAMES)
foreach(shader water_fragment water_ray_fragment water_copy_fragment water_copy_msaa_fragment
        water_caustics_vertex water_caustics_fragment water_field_compute water_noise_fragment)
    string(TOUPPER "${shader}" variable)
    list(APPEND PUSU_WATER_SHADER_INPUTS "${PUSU_SHADER_BINARY}/${shader}.spv")
    list(APPEND PUSU_WATER_SHADER_ARGUMENTS "-D${variable}=${PUSU_SHADER_BINARY}/${shader}.spv")
    string(APPEND PUSU_WATER_SHADER_NAMES "${shader},")
endforeach()
add_custom_command(OUTPUT "${PUSU_SHADER_BINARY}/renderer_vulkan_water_shaders.hpp"
    COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${PUSU_SHADER_BINARY}/renderer_vulkan_water_shaders.hpp"
        "-DNAMES=${PUSU_WATER_SHADER_NAMES}" ${PUSU_WATER_SHADER_ARGUMENTS} -P "${CMAKE_SOURCE_DIR}/cmake/embed_spirv.cmake"
    DEPENDS ${PUSU_WATER_SHADER_INPUTS} "${CMAKE_SOURCE_DIR}/cmake/embed_spirv.cmake"
    VERBATIM)
add_custom_target(pusu_vulkan_shaders DEPENDS "${PUSU_SHADER_BINARY}/renderer_vulkan_shaders.hpp"
    "${PUSU_SHADER_BINARY}/renderer_vulkan_water_shaders.hpp")
pkg_check_modules(SDL REQUIRED IMPORTED_TARGET sdl2 SDL2_image SDL2_mixer)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavformat libavcodec libavutil libswresample libswscale)
add_library(pusu_runtime STATIC
    src/gamepad.cpp src/game.cpp src/game_hosts.cpp src/game_scene.cpp src/game_save.cpp
    src/game_actors.cpp src/game_audio.cpp src/game_effects.cpp
    src/game_materials.cpp src/game_props.cpp src/game_menu.cpp
    src/game_spatial.cpp src/game_triggers.cpp src/game_interactions.cpp src/game_ragdoll.cpp
    src/renderer.cpp src/renderer_shared.cpp src/renderer_cube_cache.cpp
    src/renderer_vulkan.cpp src/renderer_vulkan_raster.cpp
    src/renderer_vulkan_quality.cpp src/renderer_vulkan_rt.cpp
    src/renderer_vulkan_water.cpp src/water.cpp
    src/interface.cpp src/live_settings.cpp src/media.cpp src/scene_math.cpp)
add_dependencies(pusu_runtime pusu_vulkan_shaders)
target_include_directories(pusu_runtime PRIVATE "${PUSU_SHADER_BINARY}")
target_link_libraries(pusu_runtime PUBLIC pusu_core pusu_settings pusu_updater
    PkgConfig::SDL PkgConfig::FFMPEG GLEW::GLEW OpenGL::GL Vulkan::Vulkan pusu_squish Threads::Threads)
# Corpse ragdolls. Jolt stays private to this one library so its headers and
# floating-point options never reach the reverse-engineered game code.
include(cmake/Jolt.cmake)
add_library(pusu_ragdoll STATIC src/ragdoll.cpp)
target_compile_features(pusu_ragdoll PUBLIC cxx_std_20)
target_include_directories(pusu_ragdoll PUBLIC src)
target_link_libraries(pusu_ragdoll PRIVATE Jolt::Jolt Threads::Threads)
target_link_libraries(pusu_runtime PRIVATE pusu_ragdoll)
find_program(PUSU_DXC NAMES dxc)
set(fsr_default OFF)
if(PUSU_DXC)
    set(fsr_default ON)
endif()
option(PUSU_FSR3 "Build AMD FSR 3.1.6 upscaling and frame generation" ${fsr_default})
add_library(pusu_fsr3 STATIC src/fsr_vk.cpp)
target_compile_features(pusu_fsr3 PRIVATE cxx_std_20)
target_link_libraries(pusu_fsr3 PRIVATE Vulkan::Vulkan)
target_link_libraries(pusu_runtime PRIVATE pusu_fsr3)
if(PUSU_FSR3)
    if(NOT PUSU_DXC)
        message(FATAL_ERROR "PUSU_FSR3 needs DXC with SPIR-V support. See docs/FSR_SDK.md")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(ffx "${CMAKE_SOURCE_DIR}/third_party/fidelityfx")
    set(ffx_shaders "${PUSU_SHADER_BINARY}/fsr_shaders.hpp")
    file(GLOB_RECURSE ffx_inputs CONFIGURE_DEPENDS "${ffx}/*.h" "${ffx}/*.hlsl")
    add_custom_command(OUTPUT "${ffx_shaders}"
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/fsr_shaders.py" "${PUSU_DXC}" "${ffx_shaders}"
        DEPENDS "${CMAKE_SOURCE_DIR}/tools/fsr_shaders.py" "${PUSU_DXC}" ${ffx_inputs}
        VERBATIM)
    target_sources(pusu_fsr3 PRIVATE "${ffx_shaders}"
        "${ffx}/api/internal/ffx_assert.cpp" "${ffx}/api/internal/ffx_message.cpp"
        "${ffx}/api/internal/ffx_object_management.cpp" "${ffx}/backend/vk/ffx_vk.cpp"
        "${ffx}/upscalers/fsr3/internal/ffx_fsr3upscaler.cpp"
        "${ffx}/framegeneration/fsr3/internal/ffx_frameinterpolation.cpp"
        "${ffx}/framegeneration/fsr3/internal/ffx_opticalflow.cpp")
    target_compile_definitions(pusu_fsr3 PRIVATE PUSU_FSR3=1)
    target_include_directories(pusu_fsr3 SYSTEM PRIVATE "${ffx}" "${PUSU_SHADER_BINARY}")
    if(WIN32) # MinGW has __declspec, _countof and wcscpy_s, but the SDK still needs the C headers.
    target_compile_options(pusu_fsr3 PRIVATE -include "${ffx}/mingw.hpp")
    else()
    target_compile_options(pusu_fsr3 PRIVATE -include "${ffx}/linux.hpp")
    endif()
    target_link_libraries(pusu_fsr3 PRIVATE ZLIB::ZLIB)
    install(FILES "${ffx}/LICENSE.txt" DESTINATION share/doc/pusu RENAME FidelityFX-LICENSE.txt)
endif()
add_executable(pusu-game src/game_main.cpp)
target_link_libraries(pusu-game PRIVATE pusu_runtime)
if(WIN32)
    target_sources(pusu_runtime PRIVATE src/renderer_cube_cache_win32.cpp)
    pusu_windows_app(pusu-game "Pusu Uyanis")
endif()
set(PUSU_REVISION "")
# An unpacked source tree may sit inside a different checkout.
if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(COMMAND git rev-parse --verify HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE PUSU_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(PUSU_REVISION)
    # HEAD changes on checkout, but normal commits update the branch ref instead.
    execute_process(COMMAND git symbolic-ref -q HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE current_ref OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    foreach(ref IN ITEMS HEAD packed-refs ${current_ref})
        execute_process(COMMAND git rev-parse --git-path "${ref}" WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE ref_path OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(ref_path)
            # A packed branch gets a new loose ref on the next commit.
            file(GLOB ref_file CONFIGURE_DEPENDS "${ref_path}")
            if(ref_file)
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ref_file}")
            endif()
        endif()
    endforeach()
endif()
file(GLOB revision_marker CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/cmake/source-revision.txt")
if(NOT PUSU_REVISION AND revision_marker)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${revision_marker}")
    file(READ "${revision_marker}" archive_revision)
    string(STRIP "${archive_revision}" archive_revision)
    if(archive_revision STREQUAL "")
        message(FATAL_ERROR "Empty source revision marker")
    elseif(NOT archive_revision STREQUAL "$Format:%H$")
        set(PUSU_REVISION "${archive_revision}")
    endif()
endif()
if(DEFINED PUSU_SOURCE_COMMIT)
    if(NOT PUSU_REVISION STREQUAL "" AND NOT PUSU_REVISION STREQUAL PUSU_SOURCE_COMMIT)
        message(FATAL_ERROR "PUSU_SOURCE_COMMIT disagrees with the source revision")
    endif()
    set(PUSU_REVISION "${PUSU_SOURCE_COMMIT}")
endif()
if(PUSU_REVISION STREQUAL "" AND NOT DEFINED PUSU_SOURCE_COMMIT)
    set(PUSU_REVISION "unknown")
else()
    string(LENGTH "${PUSU_REVISION}" commit_length)
    if(NOT commit_length EQUAL 40 OR NOT PUSU_REVISION MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "Expected a full Git SHA-1 for the source revision")
    endif()
endif()
target_compile_definitions(pusu-game PRIVATE PUSU_REVISION="${PUSU_REVISION}")
install(TARGETS pusu-game RUNTIME DESTINATION bin)
set(PUSU_ACTIVITY_LOCK_MARKER "${CMAKE_BINARY_DIR}/share/pusu/activity-lock-version")
add_custom_command(OUTPUT "${PUSU_ACTIVITY_LOCK_MARKER}"
    COMMAND "${CMAKE_COMMAND}" "-DGAME=$<TARGET_FILE:pusu-game>"
        "-DOUTPUT=${PUSU_ACTIVITY_LOCK_MARKER}"
        -P "${CMAKE_SOURCE_DIR}/cmake/write_activity_marker.cmake"
    DEPENDS pusu-game "$<TARGET_FILE:pusu-game>" "${CMAKE_SOURCE_DIR}/cmake/write_activity_marker.cmake"
    VERBATIM)
add_custom_target(pusu_activity_lock_marker ALL DEPENDS "${PUSU_ACTIVITY_LOCK_MARKER}")
install(FILES "${PUSU_ACTIVITY_LOCK_MARKER}" DESTINATION share/pusu)

# The disc importer (both systems) and the GTK installer (Linux; Windows: installer_win32_main.cpp).
if(NOT WIN32)
set(PUSU_MSI_ROOT "${CMAKE_SOURCE_DIR}/.work/disc/tools/usr" CACHE PATH "Native libmsi development prefix")
find_path(PUSU_MSI_INCLUDE libmsi.h HINTS "${PUSU_MSI_ROOT}/include/libmsi-1.0" REQUIRED)
find_library(PUSU_MSI_LIBRARY NAMES msi-1.0 HINTS "${PUSU_MSI_ROOT}/lib" REQUIRED)
add_library(pusu_msi SHARED IMPORTED)
set_target_properties(pusu_msi PROPERTIES IMPORTED_LOCATION "${PUSU_MSI_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${PUSU_MSI_INCLUDE}")
find_path(PUSU_GCAB_INCLUDE libgcab.h HINTS "${PUSU_MSI_ROOT}/include/libgcab-1.0" REQUIRED)
find_library(PUSU_GCAB_LIBRARY NAMES gcab-1.0 HINTS "${PUSU_MSI_ROOT}/lib" REQUIRED)
add_library(pusu_gcab SHARED IMPORTED)
set_target_properties(pusu_gcab PROPERTIES IMPORTED_LOCATION "${PUSU_GCAB_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${PUSU_GCAB_INCLUDE}")

add_library(pusu_importer STATIC src/importer.cpp)
target_link_libraries(pusu_importer PUBLIC pusu_settings OpenSSL::Crypto
    PkgConfig::ARCHIVE PkgConfig::GIO pusu_msi pusu_gcab)

# The workspace contains a colon; only relative $ORIGIN loader paths are safe.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
if(EXISTS "${PUSU_MSI_ROOT}/lib/libmsi-1.0.so.0.0.0")
    configure_file("${PUSU_MSI_ROOT}/lib/libmsi-1.0.so.0.0.0"
        "${CMAKE_BINARY_DIR}/lib/libmsi-1.0.so.0" COPYONLY)
    configure_file("${PUSU_MSI_ROOT}/lib/libgcab-1.0.so.0.3.0"
        "${CMAKE_BINARY_DIR}/lib/libgcab-1.0.so.0" COPYONLY)
    install(FILES "${CMAKE_BINARY_DIR}/lib/libmsi-1.0.so.0"
        "${CMAKE_BINARY_DIR}/lib/libgcab-1.0.so.0" DESTINATION lib)
endif()
else()
    # The same libmsi/GCab versions from the pinned MSYS2 sysroot; publication in importer_win32.cpp.
    pkg_check_modules(MSI REQUIRED IMPORTED_TARGET libmsi-1.0 libgcab-1.0)
    add_library(pusu_importer STATIC src/importer.cpp src/importer_win32.cpp)
    target_link_libraries(pusu_importer PUBLIC pusu_settings pusu_platform OpenSSL::Crypto
        PkgConfig::ARCHIVE PkgConfig::GIO PkgConfig::MSI ole32 uuid shell32 advapi32)
    target_compile_definitions(pusu_importer PRIVATE PUSU_VERSION="${PUSU_VERSION}")
    # Portable ZIP: pusu-game.exe --import SOURCE.
    target_link_libraries(pusu-game PRIVATE pusu_importer)
    # Setup wizard, uninstaller and second half of the in-game update.
    add_executable(pusu-installer WIN32 src/installer_win32_main.cpp)
    target_link_libraries(pusu-installer PRIVATE pusu_importer pusu_updater gdiplus ole32 uuid shell32)
    target_link_options(pusu-installer PRIVATE -municode)
    pusu_windows_app(pusu-installer "Pusu Uyanis setup")
    install(TARGETS pusu-installer RUNTIME DESTINATION bin)
    foreach(art installer.png pusu.png)
        configure_file("${CMAKE_SOURCE_DIR}/packaging/art/${art}" "${CMAKE_BINARY_DIR}/share/pusu/${art}" COPYONLY)
        install(FILES "${CMAKE_SOURCE_DIR}/packaging/art/${art}" DESTINATION share/pusu)
    endforeach()
endif()

# Download and verification only; installing a release is the installer's job.
# The game's update menu links it, so it builds on Windows too.
add_library(pusu_updater STATIC src/updater.cpp src/update_client.cpp)
target_include_directories(pusu_updater PUBLIC src)
target_compile_features(pusu_updater PUBLIC cxx_std_20)
target_link_libraries(pusu_updater PUBLIC OpenSSL::Crypto PkgConfig::CURL PkgConfig::JSON Threads::Threads)
target_compile_definitions(pusu_updater PUBLIC PUSU_VERSION="${PUSU_VERSION}")
if(WIN32) # The Windows update payload is a ZIP.
    target_link_libraries(pusu_updater PUBLIC pusu_platform PkgConfig::ARCHIVE)
endif()
if(NOT WIN32)
add_executable(pusu-installer src/installer_main.cpp)
target_link_libraries(pusu-installer PRIVATE pusu_importer pusu_updater PkgConfig::GTK Threads::Threads)
add_dependencies(pusu-installer pusu_activity_lock_marker)
set(PUSU_SETUP_ART_DIR "${CMAKE_SOURCE_DIR}/packaging/art" CACHE PATH "Local installer.png and pusu.png inputs")
foreach(art installer.png pusu.png)
    configure_file("${PUSU_SETUP_ART_DIR}/${art}" "${CMAKE_BINARY_DIR}/share/pusu/${art}" COPYONLY)
    install(FILES "${PUSU_SETUP_ART_DIR}/${art}" DESTINATION share/pusu)
endforeach()
install(TARGETS pusu-installer RUNTIME DESTINATION bin)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(check_assets checks/assets.cpp)
    target_link_libraries(check_assets PRIVATE pusu_core)
    add_executable(check_script_vm checks/script_vm.cpp)
    target_link_libraries(check_script_vm PRIVATE pusu_core)
    add_executable(check_resources checks/resources.cpp)
    target_link_libraries(check_resources PRIVATE pusu_core)
    add_executable(check_settings checks/settings.cpp)
    target_link_libraries(check_settings PRIVATE pusu_settings)
    add_executable(check_importer checks/importer.cpp)
    target_link_libraries(check_importer PRIVATE pusu_importer)
    # Installed-game and ZIP sources against the imported data (PUSU_ASSET_ROOT).
    add_executable(check_import_sources checks/import_sources.cpp)
    target_link_libraries(check_import_sources PRIVATE pusu_importer PkgConfig::ARCHIVE)
    target_compile_options(check_import_sources PRIVATE -UNDEBUG)
    add_test(NAME import_sources COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\"" "$<TARGET_FILE:check_import_sources>")
    set_tests_properties(import_sources PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(check_updater checks/updater.cpp)
    target_link_libraries(check_updater PRIVATE pusu_updater)
    # In-game update against a loopback test release: checks/update_flow.py drives it.
    add_executable(check_update_client checks/update_client.cpp)
    target_link_libraries(check_update_client PRIVATE pusu_updater)
    add_test(NAME update_flow COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/checks/update_flow.py"
        headless "$<TARGET_FILE:check_update_client>")
    add_executable(check_scene_math checks/scene_math.cpp)
    target_link_libraries(check_scene_math PRIVATE pusu_runtime)
    add_executable(check_game_triggers checks/game_triggers.cpp)
    target_link_libraries(check_game_triggers PRIVATE pusu_runtime)
    add_executable(check_interface checks/interface.cpp src/game_save.cpp src/media.cpp)
    target_compile_definitions(check_interface PRIVATE PUSU_GAME_SAVE_CHECK)
    target_link_libraries(check_interface PRIVATE pusu_runtime)
    # Save and load check with slowed background writes (checkpoints, player.psv).
    add_test(NAME save_files COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\" --saves"
        "$<TARGET_FILE:check_interface>")
    set_tests_properties(save_files PROPERTIES SKIP_RETURN_CODE 77)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_interface PRIVATE -UNDEBUG)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # Private imported-data check. Only the probe calls the game audio hosts directly.
            add_executable(check_audio_start checks/audio_start.cpp src/media.cpp)
            target_compile_definitions(check_audio_start PRIVATE PUSU_AUDIO_CHECK)
            target_link_libraries(check_audio_start PRIVATE pusu_runtime)
            target_compile_options(check_audio_start PRIVATE -fno-access-control)
            target_link_options(check_audio_start PRIVATE
                -Wl,--wrap=Mix_PlayChannel -Wl,--wrap=Mix_PlayChannelTimed)
        endif()
    endif()
    # Imported-data cutscene camera replay. Set PUSU_ASSET_ROOT in the test
    # environment to run it; without data CTest reports it as skipped.
    add_executable(check_cutscene_camera checks/cutscene_camera.cpp)
    target_link_libraries(check_cutscene_camera PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_cutscene_camera PRIVATE -fno-access-control)
    endif()
    add_test(NAME cutscene_camera COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_cutscene_camera>")
    set_tests_properties(cutscene_camera PROPERTIES SKIP_RETURN_CODE 77)
    # Imported-data camera smoothness: a scripted turn at 60, 144 and 240 Hz, presentation only.
    add_executable(check_camera_smooth checks/camera_smooth.cpp)
    target_link_libraries(check_camera_smooth PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_camera_smooth PRIVATE -fno-access-control)
    endif()
    add_test(NAME camera_smooth COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_camera_smooth>")
    set_tests_properties(camera_smooth PROPERTIES SKIP_RETURN_CODE 77)
    # Imported-data ragdoll probe on steep ground (see docs/RAGDOLLS.md).
    add_executable(check_ragdoll_steep checks/ragdoll_steep.cpp)
    target_link_libraries(check_ragdoll_steep PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_ragdoll_steep PRIVATE -fno-access-control)
    endif()
    # In-game settings pages and live apply without a GPU (imported data required).
    add_executable(check_live_settings checks/live_settings.cpp)
    target_link_libraries(check_live_settings PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_live_settings PRIVATE -fno-access-control -UNDEBUG)
    endif()
    add_test(NAME live_settings COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_live_settings>")
    set_tests_properties(live_settings PROPERTIES SKIP_RETURN_CODE 77)
    # Real-play ragdoll probe: enemies with their AI, killed by the player's gun.
    add_executable(check_ragdoll_play checks/ragdoll_play.cpp)
    target_link_libraries(check_ragdoll_play PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_ragdoll_play PRIVATE -fno-access-control)
    endif()
    # Physically plausible deaths at drops (docs/RAGDOLLS.md): the enemy stands still where it is
    # put and the player's magnum shoots it from the side that pushes it towards PUSH. "fall":
    # it falls and lands MIN..MAX below where it died, at most REACH away (stairs: tumbles down
    # the real steps of the surlar_4 courtyard flight and stays on it; scaffold edge and wall
    # top: falls the full height to the foot). "stay": pushed inward 1 m from an edge, on its
    # scaffold post, or on a 15-18 degree hill, it stays within TRAVEL. Every case: never rises
    # more than 30 units, rests within 10 s, never ends inside a solid brush.
    foreach(spec "stairs|4|60|-|-4779,4897|fall,60,350,400"
                 "scaffold_edge|2|367|bot_surlar_2_3:3066,501,601|3151,416|fall,400,600,300"
                 "scaffold_post|2|367|-|2900,520|stay,120"
                 "wall_top|1|714|-|6000,-1748|fall,300,450,300"
                 "wall_back|1|714|bot_surlar_1_11:6186,-1748,457|6400,-1748|stay,120"
                 "hill|3|422|bot_surlar_3_2:1513,848,49|1513,1000|stay,100"
                 "hill_18|1|710|bot_surlar_1_6:3589,-2544,-10|3450,-2544|stay,100")
        string(REPLACE "|" ";" case "${spec}")
        list(GET case 0 name)
        list(GET case 1 chapter)
        list(GET case 2 bot)
        list(GET case 3 place)
        list(GET case 4 push)
        list(GET case 5 expect)
        set(environment "")
        if(NOT place STREQUAL "-")
            set(environment "RAGDOLL_PLACE=${place} ")
        endif()
        add_test(NAME ragdoll_real_${name} COMMAND sh -c
            "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec env ${environment}\"$0\" \"$PUSU_ASSET_ROOT\" ${chapter} --kill --enable --still --delay 300 --weapon magnum --after 2 --push ${push} --expect ${expect} ${bot}"
            "$<TARGET_FILE:check_ragdoll_play>")
        set_tests_properties(ragdoll_real_${name} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
    # Enemies whose on_dead script swaps them for an authored fall from their post
    # (docs/RAGDOLLS.md, "Falls from a post"). Off the post, ragdolls on: the body is drawn
    # where it fell and the demo is not (the owner's Harabe report: bot_surlar_2_3 walked off
    # its scaffold, then its death showed a body falling from the empty scaffold). On the post,
    # or with ragdolls off: the authored fall, as in the original.
    foreach(spec "harabe_off_post|2|367|bot_surlar_2_3|bot_surlar_2_3:3095,52,130|0"
                 "harabe_on_post|2|367|bot_surlar_2_3|-|0"
                 "harabe_original|2|367|bot_surlar_2_3|bot_surlar_2_3:3095,52,130|1"
                 "wall_off_post|1|714|bot_surlar_1_11|bot_surlar_1_11:6060,-1760,125|0"
                 "wall_on_post|1|714|bot_surlar_1_11|-|0")
        string(REPLACE "|" ";" case "${spec}")
        list(GET case 0 name)
        list(GET case 1 chapter)
        list(GET case 2 bot)
        list(GET case 3 enemy)
        list(GET case 4 place)
        list(GET case 5 off)
        set(environment "")
        if(NOT place STREQUAL "-")
            set(environment "RAGDOLL_PLACE=${place} ")
        endif()
        if(off STREQUAL "1")
            set(environment "${environment}RAGDOLL_OFF=1 ")
        endif()
        add_test(NAME ragdoll_real_${name} COMMAND sh -c
            "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec env ${environment}\"$0\" \"$PUSU_ASSET_ROOT\" ${chapter} --kill --weapon cz75 --substitute ${enemy} ${bot}"
            "$<TARGET_FILE:check_ragdoll_play>")
        set_tests_properties(ragdoll_real_${name} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
    # Imported-data real death: prompt after the dying clip, Enter reloads the checkpoint.
    add_executable(check_death_retry checks/death_retry.cpp)
    target_link_libraries(check_death_retry PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_death_retry PRIVATE -fno-access-control)
    endif()
    add_test(NAME death_retry COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_death_retry>")
    set_tests_properties(death_retry PROPERTIES SKIP_RETURN_CODE 77)
    # Imported-data first use: everything play shows (shots, death, pickup, explosion) loads with the level.
    add_executable(check_first_use checks/first_use.cpp)
    target_link_libraries(check_first_use PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_first_use PRIVATE -fno-access-control)
    endif()
    add_test(NAME first_use COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_first_use>")
    set_tests_properties(first_use PROPERTIES SKIP_RETURN_CODE 77)
    # Imported-data loading screen: the level picture before every level and save load.
    add_executable(check_loading_screen checks/loading_screen.cpp)
    target_link_libraries(check_loading_screen PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_loading_screen PRIVATE -fno-access-control)
    endif()
    add_test(NAME loading_screen COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_loading_screen>")
    set_tests_properties(loading_screen PROPERTIES SKIP_RETURN_CODE 77)
    # GPU: the loading picture reaches the display at a steady rate (no adaptive-sync flicker).
    # Runs the game in a private virtual KWin, so only with PUSU_GPU_CHECKS=1.
    foreach(renderer vulkan opengl)
        add_test(NAME loading_flicker_${renderer} COMMAND sh -c
            "[ -n \"$PUSU_ASSET_ROOT\" ] && [ -n \"$PUSU_GPU_CHECKS\" ] || exit 77; exec \"$1\" -B \"$2\" \"$0\" \"$PUSU_ASSET_ROOT\" --renderer ${renderer}"
            "$<TARGET_FILE:pusu-game>" "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/checks/loading_flicker.py")
        set_tests_properties(loading_flicker_${renderer} PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
    endforeach()
    # GPU: with the frame cap (40) play reaches the display at a steady rate (no adaptive-sync
    # flicker). Private virtual KWin, so only with PUSU_GPU_CHECKS=1.
    add_test(NAME play_flicker COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] && [ -n \"$PUSU_GPU_CHECKS\" ] || exit 77; exec \"$1\" -B \"$2\" \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:pusu-game>" "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/checks/play_flicker.py")
    set_tests_properties(play_flicker PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
    # GPU: repeated shots with ray-traced lighting and the muzzle light never make the renderer upload
    # (and wait for the GPU) again. Builds a probe from this build tree; private virtual KWin.
    add_test(NAME shot_hitch COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] && [ -n \"$PUSU_GPU_CHECKS\" ] || exit 77; exec \"$0\" -B \"$1\" --check --build \"$2\" --data \"$PUSU_ASSET_ROOT\""
        "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/checks/shot_hitch.py" "${CMAKE_BINARY_DIR}")
    set_tests_properties(shot_hitch PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
    # Ragdolls switched off and on mid-level from the in-game settings.
    add_executable(check_ragdoll_switch checks/ragdoll_switch.cpp)
    target_link_libraries(check_ragdoll_switch PRIVATE pusu_runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(check_ragdoll_switch PRIVATE -fno-access-control -UNDEBUG)
    endif()
    add_test(NAME ragdoll_switch COMMAND sh -c
        "[ -n \"$PUSU_ASSET_ROOT\" ] || exit 77; exec \"$0\" \"$PUSU_ASSET_ROOT\""
        "$<TARGET_FILE:check_ragdoll_switch>")
    set_tests_properties(ragdoll_switch PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(check_renderer src/renderer_shared.cpp)
    target_compile_definitions(check_renderer PRIVATE PUSU_RENDERER_MATH_CHECK)
    target_link_libraries(check_renderer PRIVATE pusu_runtime)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME game_cli COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/checks/game_cli.py" "$<TARGET_FILE:pusu-game>")
    add_test(NAME importer_cleanup COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/checks/importer_cleanup.py" "$<TARGET_FILE:check_importer>")
    pkg_check_modules(SDL_VIRTUAL QUIET sdl2>=2.0.14)
    if(SDL_VIRTUAL_FOUND)
        add_executable(check_gamepad checks/gamepad.cpp)
        target_link_libraries(check_gamepad PRIVATE pusu_runtime)
        add_test(NAME gamepad COMMAND check_gamepad)
    endif()
    foreach(check physical_material physical_lights ragdoll water)
        add_executable(check_${check} checks/${check}.cpp)
        target_link_libraries(check_${check} PRIVATE pusu_runtime)
    endforeach()
    foreach(check assets script_vm resources settings importer updater scene_math game_triggers renderer physical_material physical_lights ragdoll water)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(check_${check} PRIVATE -UNDEBUG)
        endif()
        add_test(NAME ${check} COMMAND check_${check})
    endforeach()
    # FSR video memory bound without a window (docs/FSR.md "Video memory"); skipped without a capable Vulkan GPU.
    if(PUSU_FSR3)
        add_executable(check_fsr_vram checks/fsr_vram.cpp)
        target_include_directories(check_fsr_vram PRIVATE src)
        target_link_libraries(check_fsr_vram PRIVATE pusu_fsr3 Vulkan::Vulkan)
        add_test(NAME fsr_vram COMMAND check_fsr_vram)
        set_tests_properties(fsr_vram PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
