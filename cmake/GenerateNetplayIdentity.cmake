# Build-time generator for gba_netplay_build_identity.cpp.
# Produces the exact same gba-source-identity/2 SHA-256 digest as upstream
# GbaNetplayIdentity.cmake without attaching CONFIGURE_DEPENDS /
# CMAKE_CONFIGURE_DEPENDS to 200+ source files (which previously forced full
# CMake reconfigure + VerifyGlobs + src/main.cpp rebuild on every edit).
#
# When FAST_DEV_ID is ON, emits a fast git-HEAD dev identifier instead of
# hashing the full source tree.

function(mf_source_digest source output)
    file(READ "${source}" contents)
    string(REPLACE "\r\n" "\n" contents "${contents}")
    string(SHA256 digest "${contents}")
    set(${output} "${digest}" PARENT_SCOPE)
endfunction()

if(FAST_DEV_ID)
    set(_git_head "unknown")
    find_program(_git_exe git)
    if(_git_exe)
        execute_process(
            COMMAND "${_git_exe}" -C "${GAME_ROOT}" rev-parse --short=12 HEAD
            OUTPUT_VARIABLE _git_out
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE _git_rc
        )
        if(_git_rc EQUAL 0 AND NOT _git_out STREQUAL "")
            set(_git_head "${_git_out}")
        endif()
    endif()
    set(digest "dev-${_git_head}")
else()
    set(identity "gba-source-identity/2\n")
    foreach(group engine game generated network rollback)
        if(group STREQUAL "engine")
            set(root "${ENGINE_ROOT}/src")
        elseif(group STREQUAL "game")
            set(root "${GAME_ROOT}/src")
        elseif(group STREQUAL "generated")
            set(root "${GENERATED_ROOT}")
        elseif(group STREQUAL "network")
            set(root "${ENGINE_ROOT}/external/recomp-net")
        else()
            set(root "${ENGINE_ROOT}/external/rbengine")
        endif()
        if(NOT EXISTS "${root}")
            continue()
        endif()
        file(GLOB_RECURSE sources
            "${root}/*.c" "${root}/*.cpp" "${root}/*.h" "${root}/*.hpp")
        list(SORT sources)
        foreach(source IN LISTS sources)
            file(RELATIVE_PATH relative "${root}" "${source}")
            if((group STREQUAL "network" OR group STREQUAL "rollback") AND
               NOT relative MATCHES "^(src|include)/")
                continue()
            endif()
            mf_source_digest("${source}" file_digest)
            string(APPEND identity "${group}/${relative}=${file_digest}\n")
        endforeach()
    endforeach()
    foreach(source "${ENGINE_ROOT}/CMakeLists.txt" "${GAME_ROOT}/CMakeLists.txt")
        if(EXISTS "${source}")
            mf_source_digest("${source}" file_digest)
            string(APPEND identity "cmake=${file_digest}\n")
        endif()
    endforeach()
    string(SHA256 digest "${identity}")
endif()

get_filename_component(_out_dir "${OUTPUT_CPP}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")
set(_tmp_cpp "${OUTPUT_CPP}.tmp")
file(WRITE "${_tmp_cpp}"
    "// Generated at build time by cmake/GenerateNetplayIdentity.cmake\n"
    "extern const char* const g_gbarecomp_netplay_build_id = \"${digest}\";\n"
)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_tmp_cpp}" "${OUTPUT_CPP}"
)
file(REMOVE "${_tmp_cpp}")
