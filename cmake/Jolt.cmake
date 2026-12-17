include_guard(GLOBAL)
include(FetchContent)

# Jolt Physics 5.3.0 (MIT), used only by the corpse ragdolls in src/ragdoll.cpp.
# The archive is pinned by SHA-256. An offline build (the release container runs
# without network) points PUSU_JOLT_ARCHIVE at a local copy of the same tarball.
set(PUSU_JOLT_VERSION "5.3.0")
set(PUSU_JOLT_SHA256 "e7f9621e480646c434150e1fbe3a9410f4ec4b04ffe54791e0678326b741b918")
set(PUSU_JOLT_UPSTREAM "https://codeload.github.com/jrouwe/JoltPhysics/tar.gz/refs/tags/v${PUSU_JOLT_VERSION}")
set(PUSU_JOLT_ARCHIVE "" CACHE FILEPATH "Local JoltPhysics v5.3.0 source tarball for offline builds")

# Jolt's option names are generic. Scope them to its subdirectory.
function(pusu_add_jolt)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    # Baseline x86-64 only, like the rest of the game: no SSE4, AVX, FMA or BMI.
    foreach(flag OVERRIDE_CXX_FLAGS INTERPROCEDURAL_OPTIMIZATION ENABLE_ALL_WARNINGS
            GENERATE_DEBUG_SYMBOLS ENABLE_INSTALL DEBUG_RENDERER_IN_DEBUG_AND_RELEASE
            PROFILER_IN_DEBUG_AND_RELEASE FLOATING_POINT_EXCEPTIONS_ENABLED
            USE_SSE4_1 USE_SSE4_2 USE_AVX USE_AVX2 USE_AVX512 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD
            ENABLE_OBJECT_STREAM USE_ASSERTS DOUBLE_PRECISION OBJECT_LAYER_BITS_32)
        set(${flag} OFF)
    endforeach()
    # The same inputs give the same rest pose on every machine and compiler.
    set(CROSS_PLATFORM_DETERMINISTIC ON)
    set(CPP_RTTI_ENABLED ON)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    if(PUSU_JOLT_ARCHIVE)
        set(source "${PUSU_JOLT_ARCHIVE}")
    else()
        set(source "${PUSU_JOLT_UPSTREAM}")
    endif()
    FetchContent_Declare(jolt
        URL "${source}"
        URL_HASH SHA256=${PUSU_JOLT_SHA256}
        DOWNLOAD_NAME JoltPhysics-${PUSU_JOLT_VERSION}.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        SOURCE_SUBDIR Build SYSTEM EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(jolt)
    set(PUSU_JOLT_LICENSE "${jolt_SOURCE_DIR}/LICENSE" PARENT_SCOPE)
    file(WRITE "${CMAKE_BINARY_DIR}/share/licenses/JoltPhysics/SOURCE.txt"
        "JoltPhysics ${PUSU_JOLT_VERSION}, statically linked into pusu-game for corpse ragdolls.\n"
        "Source: ${PUSU_JOLT_UPSTREAM}\n"
        "SHA-256: ${PUSU_JOLT_SHA256}\n"
        "Build options: baseline x86-64 (no SSE4/AVX/FMA), cross-platform deterministic, single precision.\n")
    configure_file("${jolt_SOURCE_DIR}/LICENSE"
        "${CMAKE_BINARY_DIR}/share/licenses/JoltPhysics/LICENSE" COPYONLY)
    install(FILES "${jolt_SOURCE_DIR}/LICENSE" DESTINATION share/doc/pusu RENAME JoltPhysics-LICENSE.txt)
endfunction()
pusu_add_jolt()
