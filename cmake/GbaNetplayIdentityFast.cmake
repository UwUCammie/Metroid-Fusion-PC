# Build-time netplay source identity without configure-time file globs.
# Replaces upstream gbarecomp_target_netplay_identity's CONFIGURE_DEPENDS +
# CMAKE_CONFIGURE_DEPENDS loop with a build-time custom command using
# copy_if_different into a tiny generated .cpp translation unit.

option(GBARECOMP_NETPLAY_FAST_DEV_ID
    "Use fast git/dev build id instead of hashing all sources" OFF)

set(_MF_NETPLAY_IDENTITY_GENERATOR "${CMAKE_CURRENT_LIST_DIR}/GenerateNetplayIdentity.cmake")

function(mf_target_netplay_identity target engine_root game_root generated_root)
    cmake_path(NORMAL_PATH engine_root)
    set(_id_dir "${CMAKE_CURRENT_BINARY_DIR}/${target}-netplay")
    set(_id_header "${_id_dir}/gba_netplay_build_identity.h")
    set(_id_cpp "${_id_dir}/gba_netplay_build_identity.cpp")
    set(_id_stamp "${_id_dir}/gba_netplay_build_identity.stamp")

    # Stable header: never changes after configure, so src/main.cpp does not
    # recompile when unrelated sources change.
    file(CONFIGURE OUTPUT "${_id_header}" CONTENT
        "#pragma once\nextern const char* const g_gbarecomp_netplay_build_id;\n#define GBARECOMP_NETPLAY_BUILD_ID g_gbarecomp_netplay_build_id\n"
        @ONLY)

    if(GBARECOMP_NETPLAY_FAST_DEV_ID)
        set(_fast_flag 1)
    else()
        set(_fast_flag 0)
    endif()

    # The stamp file is intentionally never created so Ninja/Make always invokes
    # the fast generator script at build time; copy_if_different keeps _id_cpp's
    # mtime untouched when the digest has not changed (restat prunes downstream).
    add_custom_command(
        OUTPUT "${_id_stamp}" "${_id_cpp}"
        COMMAND "${CMAKE_COMMAND}"
            "-DENGINE_ROOT=${engine_root}"
            "-DGAME_ROOT=${game_root}"
            "-DGENERATED_ROOT=${generated_root}"
            "-DOUTPUT_CPP=${_id_cpp}"
            "-DFAST_DEV_ID=${_fast_flag}"
            -P "${_MF_NETPLAY_IDENTITY_GENERATOR}"
        COMMENT "Updating netplay build identity"
        VERBATIM
    )
    target_sources(${target} PRIVATE "${_id_cpp}")
    target_include_directories(${target} PRIVATE "${_id_dir}")
endfunction()
