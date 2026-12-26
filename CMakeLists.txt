cmake_minimum_required(VERSION 3.20)
project(MetroidFusionRecomp C CXX)
enable_testing()
if(WIN32)
    enable_language(RC)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build compute optimizations:
# - Serialize heavy links under Ninja (JOB_POOL_LINK) so 38 targets never spike RAM/swap.
# - Auto-detect sccache/ccache when CMAKE_*_COMPILER_LAUNCHER is unset.
# - Prefer lld on Linux/ELF when available (3-5x faster links, lower peak RAM).
option(MF_BUILD_TESTS "Build unit and framework test targets as part of the default target" ON)
option(MF_ENABLE_LTO "Enable LTO/IPO on runtime targets in Release builds" ON)
option(MF_ENABLE_COMPILER_CACHE "Use sccache or ccache when available" ON)
option(MF_USE_LLD "Use lld linker on Linux when available" ON)

if(CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED CMAKE_JOB_POOLS)
    set(CMAKE_JOB_POOLS "link=2")
    set(CMAKE_JOB_POOL_LINK link)
endif()

if(MF_ENABLE_COMPILER_CACHE AND NOT CMAKE_C_COMPILER_LAUNCHER AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(MF_COMPILER_CACHE NAMES sccache ccache)
    if(MF_COMPILER_CACHE)
        set(CMAKE_C_COMPILER_LAUNCHER "${MF_COMPILER_CACHE}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${MF_COMPILER_CACHE}")
        message(STATUS "Compiler cache: ${MF_COMPILER_CACHE}")
    endif()
endif()

if(MF_USE_LLD AND UNIX AND NOT APPLE
        AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"
        AND NOT CMAKE_EXE_LINKER_FLAGS MATCHES "-fuse-ld=")
    find_program(MF_LLD_EXECUTABLE NAMES ld.lld lld)
    if(MF_LLD_EXECUTABLE)
        add_link_options(-fuse-ld=lld)
        message(STATUS "Linker: lld (${MF_LLD_EXECUTABLE})")
    endif()
endif()

set(GBARECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/gbarecomp" CACHE PATH "Pinned project framework")
# The packaged runner loads both cartridge and firmware at runtime.
set(GBARECOMP_GENERATED_BIOS_DIR "${CMAKE_CURRENT_BINARY_DIR}/no-generated-bios"
    CACHE PATH "Empty BIOS source directory for the ROM-loading runner" FORCE)
set(GBARECOMP_TOMLPP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps/tomlplusplus" CACHE PATH "Pinned local toml++")
set(RECOMP_UI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/recomp-ui" CACHE PATH "Pinned launcher UI")
# In-game settings menu (Esc / Guide / right-stick click): the runtime builds
# it from recomp-ui's shared runtime-UI model when this root is set.
set(GBARECOMP_RUNTIME_UI_ROOT "${RECOMP_UI_ROOT}" CACHE PATH "In-game settings menu (recomp-ui)")
set(GBARECOMP_SELFHEAL_RECOMPILE_DEFAULT OFF CACHE BOOL "Use interpreter fallback without a host compiler" FORCE)
set(GBARECOMP_NETPLAY ON CACHE BOOL "Build the two-to-four-player netplay adapter" FORCE)
add_subdirectory("${GBARECOMP_ROOT}" framework EXCLUDE_FROM_ALL)
# EXCLUDE_FROM_ALL above keeps the framework's test and peer executables out
# of the default build, which leaves ctest unable to find them. Put the
# executables the registered tests run back into the default build (the
# release build names its target explicitly and is unaffected).
# The netplay view/launch tests exercise the runtime UI, whose ImGui core
# lives in game_launcher_ui in this build configuration (defined below;
# CMake resolves the later-created target at generate time).
if(TARGET multiplayer_view_tests)
    target_link_libraries(multiplayer_view_tests PRIVATE game_launcher_ui)
endif()
if(TARGET multiplayer_launch_tests)
    target_link_libraries(multiplayer_launch_tests PRIVATE game_launcher_ui)
endif()
if(MF_BUILD_TESTS)
    foreach(MF_TARGET IN ITEMS
            armv4t_tests audio_drc_tests bus_tests codegen_shards_tests
            codegen_tests color_lut_tests config_overlay_smoke decoder_smoke
            diagnostic_capture_tests dma_tests function_finder_tests gpio_tests
            heal_gate_tests interpreter_smoke irq_tests link_branch_tests
            link_tests mod_audio_tests mod_state_tests multiplayer_launch_tests
            multiplayer_match_peer multiplayer_netplay_peer
            multiplayer_netplay_tests multiplayer_session_tests
            multiplayer_view_tests ppu_smoke_tests presentation_layout_tests
            recompile_config_tests rtc_tests save_config_tests
            selfheal_cluster_test symbol_lookup_smoke thumb_tests timer_tests
            touch_input_tests wireless_tests)
        if(TARGET "${MF_TARGET}")
            set_property(TARGET "${MF_TARGET}" PROPERTY EXCLUDE_FROM_ALL OFF)
        endif()
    endforeach()
    unset(MF_TARGET)
endif()

# Optimize calls between the interpreter, scheduler, and devices in GNU release builds.
if(MF_ENABLE_LTO
        AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
        AND NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION
        AND NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT MF_RUNTIME_IPO_SUPPORTED LANGUAGES CXX)
    if(MF_RUNTIME_IPO_SUPPORTED)
        set_property(TARGET gbarecomp_armv4t gbarecomp_gba gbarecomp_runtime
            PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
endif()

get_target_property(RUNTIME_DEFINES gbarecomp_runtime COMPILE_DEFINITIONS)
list(FILTER RUNTIME_DEFINES EXCLUDE REGEX "^GBARECOMP_SRC_DIR=")
set_property(TARGET gbarecomp_runtime PROPERTY COMPILE_DEFINITIONS ${RUNTIME_DEFINES} GBARECOMP_SRC_DIR="gbarecomp")

add_executable(MetroidFusionRecomp src/main.cpp src/mf_solo.cpp src/mf_widescreen.cpp
    src/mf_quit.cpp src/mf_skin.cpp src/mf_music_playback.cpp src/mf_sax.cpp
    src/mf_fast_load.cpp src/mf_beta_hud.cpp src/mf_tracker.cpp src/mf_audio_levels.cpp src/mf_replay.cpp
    src/mf_extras.cpp src/mf_radar.cpp src/mf_infection.cpp src/mf_difficulty.cpp
    src/mf_difficulty_select.cpp src/mf_language.cpp src/mf_qol.cpp src/mf_lighting.cpp
    "${GBARECOMP_ROOT}/tools/bios_smoke/dispatch_stub.cpp")
target_sources(MetroidFusionRecomp PRIVATE src/mf_hd_pack.cpp src/lodepng.cpp)
target_sources(MetroidFusionRecomp PRIVATE src/mf_zoom.cpp)
if(WIN32)
    target_sources(MetroidFusionRecomp PRIVATE src/app.rc)
    set_source_files_properties(src/app.rc PROPERTIES
        COMPILE_FLAGS "-I${CMAKE_CURRENT_SOURCE_DIR}/src")
endif()
# The SA-X sprite pack built into the EXE (SA-X art by TheMa-X). Linked in as
# the Windows resource MF_BUILTIN_SAX (src/mf_builtin_pack.cpp); an installed
# full-body sax.mfs still replaces it. Set to an empty path to build without.
set(MF_BUILTIN_SAX_PACK "${CMAKE_CURRENT_SOURCE_DIR}/assets/sprites/sax_builtin.mfs"
    CACHE FILEPATH "SA-X sprite pack built into the EXE")
if(WIN32 AND MF_BUILTIN_SAX_PACK AND EXISTS "${MF_BUILTIN_SAX_PACK}")
    file(TO_CMAKE_PATH "${MF_BUILTIN_SAX_PACK}" MF_BUILTIN_SAX_PACK_PATH)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/mf_builtin_sax.rc.in"
        "MF_BUILTIN_SAX RCDATA \"${MF_BUILTIN_SAX_PACK_PATH}\"
")
    configure_file("${CMAKE_CURRENT_BINARY_DIR}/mf_builtin_sax.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/mf_builtin_sax.rc" COPYONLY)
    target_sources(MetroidFusionRecomp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/mf_builtin_sax.rc")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/mf_builtin_sax.rc" PROPERTIES
        OBJECT_DEPENDS "${MF_BUILTIN_SAX_PACK}")
endif()
# Test-only guest-RAM writes over --tcp. Never enable for release builds.
option(MF_DEV_TOOLS "Development TCP commands (never ship)" OFF)
if(MF_DEV_TOOLS)
    target_sources(MetroidFusionRecomp PRIVATE src/mf_dev_tools.cpp)
    target_compile_definitions(MetroidFusionRecomp PRIVATE MF_DEV_TOOLS=1)
endif()
target_include_directories(MetroidFusionRecomp PRIVATE "${RECOMP_UI_ROOT}/src/common")
target_include_directories(MetroidFusionRecomp PRIVATE "${GBARECOMP_ROOT}/src/runtime" "${GBARECOMP_ROOT}/src/armv4t")
target_link_gbarecomp_runtime_stack(MetroidFusionRecomp)
if(GBARECOMP_NETPLAY)
    target_sources(MetroidFusionRecomp PRIVATE src/mf_coop.cpp)
    target_link_libraries(MetroidFusionRecomp PRIVATE gbarecomp_netplay)
    gbarecomp_target_netplay_identity(MetroidFusionRecomp "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_BINARY_DIR}/no-generated-cartridge")
    set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS GBAGAME_NETPLAY=1)
endif()

include("${RECOMP_UI_ROOT}/recomp_ui.cmake")
add_library(game_launcher_ui STATIC src/game_launcher_boot.cpp src/mf_options.cpp src/mf_netplay.cpp src/mf_update.cpp src/mf_skin_pack.cpp src/mf_builtin_pack.cpp src/mf_text_no_freeze.cpp src/mf_music.cpp src/mf_sound_catalog.cpp src/mf_sound_retail.cpp src/mf_sprites.cpp src/mf_audio_decode.cpp src/stb_vorbis.c)
target_compile_definitions(game_launcher_ui PRIVATE MF_CUSTOM_NETPLAY=1 RECOMP_UI_HAS_NETPLAY_HOST=1)
if(WIN32)
    # WinHTTP is part of Windows; no libcurl DLL to ship.
    target_link_libraries(game_launcher_ui PUBLIC winhttp ws2_32)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(game_launcher_ui PUBLIC CURL::libcurl)
endif()
target_include_directories(game_launcher_ui PRIVATE "${GBARECOMP_ROOT}/src/runtime" "${GBARECOMP_ROOT}/src/gba"
    "${RECOMP_UI_ROOT}/src")
recomp_target_launcher_ui(game_launcher_ui CONSOLE gba)
# recomp-ui gates its netplay callbacks on this define. The actual transport
# is our uwucammie HTTPS backend in mf_netplay.cpp; the shared recomp-net
# backend is linked only to satisfy the optional host symbols.
recomp_target_launcher_netplay(game_launcher_ui)
target_include_directories(game_launcher_ui PRIVATE "${GBARECOMP_ROOT}/external/recomp-net/include")
target_include_directories(game_launcher_ui PRIVATE ${SDL2_INCLUDE_DIR})
target_link_libraries(game_launcher_ui PUBLIC ${SDL2_LIBRARY})
target_link_libraries(MetroidFusionRecomp PRIVATE game_launcher_ui)
recomp_stage_launcher_assets(MetroidFusionRecomp CONSOLE gba)
# The game's own X-parasite brand mark replaces recomp-ui's generic SNES mark.
# Runs after the shared staging above so copy_if_different keeps this one.
add_custom_command(TARGET MetroidFusionRecomp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/brand_mark.tga"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/brand_mark.tga"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/icon.png"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/icon.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/title_logo.png"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/title_logo.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/zack.png"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/zack.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/fusion_cart.png"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/fusion_cart.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/img/fusion_cart_unknown.png"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/img/fusion_cart_unknown.png"
    # Navigation Room theme fonts (SIL OFL 1.1, licenses alongside).
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/fonts"
    # Detailed sector maps the run-replay viewer draws its route over.
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/maps"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/maps"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Rajdhani-SemiBold.ttf"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Rajdhani-OFL.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/ShareTechMono-Regular.ttf"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/ShareTechMono-OFL.txt"
        "$<TARGET_FILE_DIR:MetroidFusionRecomp>/assets/fonts/"
    VERBATIM)

add_executable(launcher_contract tests/launcher_contract.cpp)
target_compile_definitions(launcher_contract PRIVATE RECOMP_LAUNCHER)
target_include_directories(launcher_contract PRIVATE "${GBARECOMP_ROOT}/src/runtime" "${RECOMP_UI_ROOT}/src" "${RECOMP_UI_ROOT}/src/common")
target_link_libraries(launcher_contract PRIVATE game_launcher_ui gbarecomp_gba)

add_executable(mf_sprites_test tests/mf_sprites_test.cpp src/mf_replay.cpp
    "${GBARECOMP_ROOT}/src/gba/sha1.cpp")
target_include_directories(mf_sprites_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${RECOMP_UI_ROOT}/src"
    "${RECOMP_UI_ROOT}/src/common")
target_link_libraries(mf_sprites_test PRIVATE game_launcher_ui)
add_test(NAME mf_sprites_test COMMAND mf_sprites_test)
# The test finds tools/samus/layout.tsv beside the EXE or in the working
# directory; run it from the source tree so a fresh build dir works too.
set_tests_properties(mf_sprites_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(mf_music_playback_test tests/mf_music_playback_test.cpp
    src/mf_music_playback.cpp src/mf_audio_decode.cpp src/stb_vorbis.c)
target_include_directories(mf_music_playback_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GBARECOMP_ROOT}/src/armv4t"
    "${GBARECOMP_ROOT}/src/runtime")
set(MF_TEST_MUSIC_OGG "" CACHE FILEPATH "Optional OGG or MP3 file for the custom music overlay test")
if(MF_TEST_MUSIC_OGG)
    add_test(NAME mf_music_playback_test COMMAND mf_music_playback_test "${MF_TEST_MUSIC_OGG}" "${MF_TEST_MUSIC_OGG}")
endif()

add_executable(mf_widescreen_tests tests/mf_widescreen_test.cpp
    "${GBARECOMP_ROOT}/tools/bios_smoke/dispatch_stub.cpp")
target_include_directories(mf_widescreen_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GBARECOMP_ROOT}/src/runtime"
    "${GBARECOMP_ROOT}/src/gba"
    "${GBARECOMP_ROOT}/src/armv4t")
target_link_gbarecomp_runtime_stack(mf_widescreen_tests game_launcher_ui)
add_test(NAME mf_widescreen_tests COMMAND mf_widescreen_tests)

add_executable(mf_sax_tests tests/mf_sax_test.cpp
    "${GBARECOMP_ROOT}/tools/bios_smoke/dispatch_stub.cpp")
target_include_directories(mf_sax_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GBARECOMP_ROOT}/src/runtime"
    "${GBARECOMP_ROOT}/src/gba"
    "${GBARECOMP_ROOT}/src/armv4t")
target_link_gbarecomp_runtime_stack(mf_sax_tests game_launcher_ui)
add_test(NAME mf_sax_tests COMMAND mf_sax_tests)

add_executable(mf_quit_tests tests/mf_quit_test.cpp src/mf_quit.cpp
    "${GBARECOMP_ROOT}/src/gba/sha1.cpp")
target_include_directories(mf_quit_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(MF_TEST_ROM "" CACHE FILEPATH "Optional local cartridge for the pause menu patch test")
if(MF_TEST_ROM)
    add_test(NAME mf_quit_tests COMMAND mf_quit_tests "${MF_TEST_ROM}")
endif()

install(TARGETS MetroidFusionRecomp RUNTIME DESTINATION .)

if(GBARECOMP_NETPLAY)
    add_executable(mf_skin_tests tests/mf_skin_test.cpp src/mf_skin.cpp src/mf_beta_hud.cpp
        src/mf_coop.cpp src/mf_quit.cpp src/mf_music_playback.cpp
        "${GBARECOMP_ROOT}/tools/bios_smoke/dispatch_stub.cpp")
    target_include_directories(mf_skin_tests PRIVATE src
        "${GBARECOMP_ROOT}/src/runtime" "${GBARECOMP_ROOT}/src/armv4t")
    target_link_gbarecomp_runtime_stack(mf_skin_tests game_launcher_ui)
    target_link_libraries(mf_skin_tests PRIVATE gbarecomp_netplay)
    add_test(NAME mf_skin_tests COMMAND mf_skin_tests)

    add_executable(mf_coop_features_test tests/mf_coop_features_test.cpp src/mf_skin.cpp
        src/mf_beta_hud.cpp src/mf_coop.cpp src/mf_quit.cpp src/mf_music_playback.cpp
        src/mf_widescreen.cpp src/mf_solo.cpp src/mf_sax.cpp src/mf_fast_load.cpp
        src/mf_tracker.cpp src/mf_audio_levels.cpp src/mf_replay.cpp src/mf_extras.cpp src/mf_radar.cpp
        src/mf_infection.cpp src/mf_difficulty.cpp src/mf_difficulty_select.cpp src/mf_language.cpp
        src/mf_qol.cpp src/mf_lighting.cpp src/mf_zoom.cpp "${GBARECOMP_ROOT}/tools/bios_smoke/dispatch_stub.cpp")
    target_include_directories(mf_coop_features_test PRIVATE src
        "${GBARECOMP_ROOT}/src/runtime" "${GBARECOMP_ROOT}/src/armv4t"
        "${RECOMP_UI_ROOT}/src")
    # gbarecomp_netplay calls back into the runtime UI (in-game menu), so it
    # goes inside the runtime stack's link group with the launcher UI.
    target_link_gbarecomp_runtime_stack(mf_coop_features_test game_launcher_ui gbarecomp_netplay)
    add_test(NAME mf_coop_features_test COMMAND mf_coop_features_test
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
