cmake_minimum_required(VERSION 3.25)
project(Pausewand VERSION 0.11.5 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the player may not have the MSVC redistributable installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/utf-8 /W4 /WX) # no warning stays: each is fixed when it appears

include(FetchContent)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.93.0
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_options(imgui PRIVATE /W0)

add_library(xm_core STATIC src/core/anticheat.cpp src/core/build.cpp src/core/detour.cpp src/core/imports.cpp src/core/manifest_syntax.cpp src/core/menu.cpp src/core/mod_loader.cpp src/core/pattern.cpp src/core/pixels.cpp src/core/report.cpp src/core/scan.cpp src/core/scripts.cpp src/core/start_patches.cpp src/core/i18n.cpp src/core/log_codes.cpp src/core/theme.cpp src/core/tick_queue.cpp src/core/utf16_text.cpp src/core/weights.cpp)
target_include_directories(xm_core PUBLIC src)

# Pausewand.pak: the compressed store of modules, packs, fonts and settings (Windows' own compression).
# The menu's version, for a manifest's "requires" line.
target_compile_definitions(xm_core PRIVATE PAUSEWAND_MENU_VERSION="${PROJECT_VERSION}")
add_library(xm_store STATIC src/store/store.cpp src/store/layers.cpp)
target_include_directories(xm_store PUBLIC src)
target_link_libraries(xm_store PUBLIC cabinet)
target_compile_definitions(xm_store PRIVATE NOMINMAX)

# pwfs: installs files into Pausewand.pak (pwfs add Pausewand.pak modules unreal_values.dll), lists and extracts them.
add_executable(pwfs tools/pwfs/pwfs.cpp)
target_link_libraries(pwfs PRIVATE xm_store)

add_library(xm_view STATIC src/view/menu_view.cpp src/view/image.cpp)
target_link_libraries(xm_view PUBLIC xm_core imgui ole32 windowscodecs)
target_compile_definitions(xm_view PRIVATE NOMINMAX)

add_library(Pausewand SHARED src/host/dllmain.cpp src/host/d3d12_overlay.cpp src/host/tone.cpp src/host/diagnostic.cpp src/host/early_patches.cpp src/host/files.cpp src/host/iat.cpp src/host/input_guard.cpp
    src/host/log.cpp src/host/modules.cpp src/host/nav_input.cpp)
target_include_directories(Pausewand PRIVATE sdk)
set_target_properties(Pausewand PROPERTIES SUFFIX ".asi")
target_compile_definitions(Pausewand PRIVATE NOMINMAX PAUSEWAND_VERSION="${PROJECT_VERSION}")
target_link_libraries(Pausewand PRIVATE xm_view xm_store d3d11 dxgi d3dcompiler xinput dxguid ole32 shell32 advapi32 windowscodecs version xaudio2)
# Pausewand's logo (docs/logo, its background transparent), shown at a game's title screen: its bytes built into the
# ASI, as a C array included by d3d12_overlay.cpp.
set(PAUSEWAND_LOGO "${CMAKE_CURRENT_SOURCE_DIR}/docs/logo/pausewand-logo.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PAUSEWAND_LOGO}")
file(READ "${PAUSEWAND_LOGO}" PAUSEWAND_LOGO_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," PAUSEWAND_LOGO_BYTES "${PAUSEWAND_LOGO_HEX}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/pausewand_logo.inc" "${PAUSEWAND_LOGO_BYTES}")
target_include_directories(Pausewand PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

# Example module; built into modules\, then installed into the test Pausewand.pak (below).
add_library(example_module SHARED examples/example_module/example_module.cpp)
target_include_directories(example_module PRIVATE sdk)
set_target_properties(example_module PROPERTIES OUTPUT_NAME example
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>/modules)
# Second example (docs/sdk.md): built to check it against the SDK, not put in the test pak, whose screens are references.
add_library(item_grid_example SHARED examples/item_grid/item_grid.cpp)
target_include_directories(item_grid_example PRIVATE sdk)
set_target_properties(item_grid_example PROPERTIES OUTPUT_NAME item_grid RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>/examples)
# Third example (docs/sdk.md): a drawing page, a map of its own; built to check it, not in the test pak either.
add_library(map_page_example SHARED examples/map_page/map_page.cpp)
target_include_directories(map_page_example PRIVATE sdk)
set_target_properties(map_page_example PROPERTIES OUTPUT_NAME map_page RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>/examples)

# Disassembler (MIT): instruction lengths for the ProcessEvent detour of xm_unreal, and creator tools
# built on it. The runtime does not link it.
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG v4.1.1
    GIT_SHALLOW TRUE
    GIT_SUBMODULES dependencies/zycore)
FetchContent_MakeAvailable(zydis)
target_link_libraries(xm_core PRIVATE Zydis) # core/detour: whole instructions moved into a trampoline

# Unreal game values held for the player (holder) and calls of game functions (ProcessEvent detour):
# shared by the player module and creator tools.
add_library(xm_unreal STATIC src/unreal/reader.cpp src/unreal/manifest.cpp src/unreal/calls.cpp src/unreal/holder.cpp src/unreal/inventory.cpp src/unreal/inventory_listed.cpp src/unreal/containers.cpp)
target_include_directories(xm_unreal PUBLIC src)
target_link_libraries(xm_unreal PUBLIC xm_core xm_memory Synchronization PRIVATE Zydis xm_cry) # xm_memory: the base and patch lines, read the same; Synchronization: WaitOnAddress; xm_cry: its zlib reader
target_compile_definitions(xm_unreal PRIVATE NOMINMAX)

# CryEngine games: Lua chunks run in the game's own script system, on its main thread. Shared by the player module and
# creator tools.
# Their item pictures are DDS files (BC7) in zip archives: inflated by stb_image's zlib reader, decoded by bcdec (both MIT,
# THIRD-PARTY-NOTICES.md). Single headers, used by xm_cry only: the runtime does not link them.
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 6b5799bae8a1fe3792691ef4b72ae26434c3e799
    SOURCE_SUBDIR none)
FetchContent_Declare(bcdec
    GIT_REPOSITORY https://github.com/iOrange/bcdec.git
    GIT_TAG 80859ed3b7afb1c527a2a99d70c61457bea72d0c
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(stb bcdec)
add_library(xm_cry STATIC src/cry/script.cpp src/cry/manifest.cpp src/cry/pak.cpp)
target_include_directories(xm_cry PUBLIC src)
target_include_directories(xm_cry SYSTEM PRIVATE ${stb_SOURCE_DIR} ${bcdec_SOURCE_DIR})
target_link_libraries(xm_cry PUBLIC xm_core xm_memory PRIVATE Zydis psapi) # xm_memory: the base and patch lines, read the same
target_compile_definitions(xm_cry PRIVATE NOMINMAX)

# Sealed packs (a game's manifest and theme, encrypted and signed): sealed by the creators' tools, opened by player
# modules. Windows CNG; no key in this repository.
add_library(xm_pack STATIC src/pack/pack.cpp)
target_include_directories(xm_pack PUBLIC src)
target_link_libraries(xm_pack PUBLIC bcrypt)
target_compile_definitions(xm_pack PRIVATE NOMINMAX)

# The keys of the packs the player modules open: a folder outside every repository, holding the pack_keys.inc written by
# the creators' pwpack tool. Without it the modules read plain manifests only.
set(PAUSEWAND_PACK_KEYS_DIR "" CACHE PATH "Folder of pack_keys.inc (pwpack keys), outside the repositories")
if(PAUSEWAND_PACK_KEYS_DIR)
    if(NOT EXISTS "${PAUSEWAND_PACK_KEYS_DIR}/pack_keys.inc")
        message(FATAL_ERROR "PAUSEWAND_PACK_KEYS_DIR: no pack_keys.inc in ${PAUSEWAND_PACK_KEYS_DIR}")
    endif()
    message(STATUS "the player modules open packs sealed with the keys of ${PAUSEWAND_PACK_KEYS_DIR}")
endif()

# A player module: the SDK, the pack keys when given, built into modules/ beside the runtime.
function(pausewand_player_module name)
    add_library(${name} SHARED ${ARGN})
    target_include_directories(${name} PRIVATE sdk)
    if(PAUSEWAND_PACK_KEYS_DIR)
        target_include_directories(${name} PRIVATE "${PAUSEWAND_PACK_KEYS_DIR}")
        target_compile_definitions(${name} PRIVATE XM_PACK_KEYS)
    endif()
    target_compile_definitions(${name} PRIVATE NOMINMAX)
    set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>/modules)
endfunction()

# Player module: infinite health, stamina... in Unreal 5 games, from a manifest placed next to it.
pausewand_player_module(unreal_values modules/unreal_values/unreal_values.cpp modules/unreal_values/camera.cpp modules/unreal_values/commands.cpp modules/unreal_values/enemies.cpp modules/unreal_values/library.cpp modules/unreal_values/artwork.cpp modules/unreal_values/world_map.cpp modules/unreal_values/map_files.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/unreal_values/eaches.cpp modules/unreal_values/loot.cpp modules/unreal_values/sets.cpp modules/unreal_values/weights.cpp modules/unreal_values/tables.cpp modules/unreal_values/factor_rows.cpp modules/unreal_values/first_person.cpp modules/unreal_values/outside_view.cpp modules/unreal_values/drawn_pose.cpp modules/unreal_values/fov.cpp modules/unreal_values/literals.cpp modules/unreal_values/stops.cpp modules/unreal_values/overlay.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp modules/unreal_values/objects.cpp modules/unreal_values/rows.cpp modules/unreal_values/blocks.cpp modules/unreal_values/summons.cpp
            modules/unreal_values/positions.cpp)
target_link_libraries(unreal_values PRIVATE xm_core xm_unreal xm_cry xm_pack winmm) # xm_cry: its decoder of pixels

# REDengine 3 kit: the game's console commands run on its thread, and its manifests (src/red3).
add_library(xm_red3 STATIC src/red3/bindings.cpp src/red3/console.cpp src/red3/image.cpp src/red3/objects.cpp src/red3/player_camera.cpp src/red3/manifest.cpp src/red3/files.cpp)
target_include_directories(xm_red3 SYSTEM PRIVATE ${stb_SOURCE_DIR})
target_include_directories(xm_red3 PUBLIC src)
target_link_libraries(xm_red3 PUBLIC xm_core xm_memory PRIVATE xm_cry) # xm_memory: the base and patch lines, read the same; xm_cry: its decoder of pixels, for the texture cache
target_compile_definitions(xm_red3 PRIVATE NOMINMAX)

# Player module for REDengine 3 games: the Player and World pages, from a manifest of console commands (src/red3).
pausewand_player_module(red3_values modules/red3_values/red3_values.cpp modules/red3_values/first_person.cpp modules/red3_values/world_map.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp)
target_link_libraries(red3_values PRIVATE xm_core xm_red3 xm_pack)

# REDengine 4 kit: the game's own functions, through the engine's registry, run on its thread (src/red4).
add_library(xm_red4 STATIC src/red4/engine.cpp src/red4/game_thread.cpp src/red4/native.cpp src/red4/manifest.cpp src/red4/bindings.cpp src/red4/resources.cpp src/red4/city_map.cpp)
target_include_directories(xm_red4 PUBLIC src)
target_link_libraries(xm_red4 PUBLIC xm_core xm_memory PRIVATE xm_red3 xm_cry) # xm_memory: the base and patch lines, read the same; xm_red3: the engine's key names; xm_cry: its decoder of pixels
target_compile_definitions(xm_red4 PRIVATE NOMINMAX)

# Player module for REDengine 4 games: the Player and World pages, from a manifest of the game's function calls.
pausewand_player_module(red4_values modules/red4_values/red4_values.cpp modules/red4_values/third_person.cpp modules/red4_values/world_map.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp)
target_link_libraries(red4_values PRIVATE xm_core xm_red4 xm_pack)

# Memory kit: manifests of values found from the executable's code by signatures, then followed through pointers
# (src/memory), for an engine with no names to read.
add_library(xm_memory STATIC src/memory/manifest.cpp src/memory/texts.cpp src/memory/timeact.cpp src/memory/archives.cpp src/memory/mapfiles.cpp)
target_include_directories(xm_memory PUBLIC src)
target_link_libraries(xm_memory PUBLIC xm_core)

# Player module for games read through their memory: the Player page, from a memory manifest.
pausewand_player_module(memory_values modules/memory_values/memory_values.cpp modules/memory_values/game.cpp modules/memory_values/catalog.cpp modules/memory_values/auto_loot.cpp modules/memory_values/marks.cpp modules/memory_values/world_map.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/memory_values/free_camera.cpp modules/memory_values/first_person.cpp modules/memory_values/packed.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp)
target_link_libraries(memory_values PRIVATE xm_core xm_memory xm_pack xm_cry) # xm_cry: its decoder of pixels, for the pictures

# Chrome Engine kit: the functions the engine's library exports, called on the game's thread, and its manifests (src/chrome).
add_library(xm_chrome STATIC src/chrome/manifest.cpp src/chrome/engine.cpp src/chrome/city_map.cpp)
target_include_directories(xm_chrome PUBLIC src)
target_link_libraries(xm_chrome PUBLIC xm_core xm_memory PRIVATE xm_cry) # xm_memory: the base and hold lines, read the same; xm_cry: its decoder of pixels
target_compile_definitions(xm_chrome PRIVATE NOMINMAX)

# Player module for Chrome Engine games: the same pages, from a manifest of a few signatures and lists.
pausewand_player_module(chrome_values modules/chrome_values/chrome_values.cpp modules/chrome_values/world_map.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp)
target_link_libraries(chrome_values PRIVATE xm_core xm_chrome xm_cry xm_pack) # xm_cry: its reader of zip archives, the game's .pak files

# Player module for CryEngine games: the same pages, from a manifest of Lua lines (src/cry).
pausewand_player_module(cry_values modules/cry_values/cry_values.cpp modules/cry_values/overlay.cpp modules/cry_values/third_person.cpp modules/cry_values/world_map.cpp modules/common/map_page.cpp modules/common/map_tiles.cpp modules/common/overlay.cpp modules/common/overlay_screen.cpp modules/common/overlay_icons.cpp modules/common/overlay_alerts.cpp)
target_link_libraries(cry_values PRIVATE xm_core xm_cry xm_pack winmm) # winmm: the free camera's timer precision

# The Pausewand.pak next to the built ASI, with the example module only: what host_d3d12 --asi and host_d3d11 load.
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/$<CONFIG>/Pausewand.pak
    COMMAND ${CMAKE_COMMAND} -E rm -f ${CMAKE_BINARY_DIR}/$<CONFIG>/Pausewand.pak
    COMMAND pwfs add ${CMAKE_BINARY_DIR}/$<CONFIG>/Pausewand.pak modules $<TARGET_FILE:example_module>
    DEPENDS pwfs example_module
    COMMENT "Pausewand.pak for the test hosts")
add_custom_target(test_pak ALL DEPENDS ${CMAKE_BINARY_DIR}/$<CONFIG>/Pausewand.pak)

enable_testing()

# A game's manifest and translations read as the kits read them, without the game (tools/pwcheck).
add_executable(pwcheck tools/pwcheck/pwcheck.cpp)
target_link_libraries(pwcheck PRIVATE xm_core xm_unreal xm_cry xm_red3 xm_red4 xm_memory xm_chrome)

add_executable(core_tests tests/core_tests.cpp modules/unreal_values/rows.cpp modules/common/map_tiles.cpp)
target_link_libraries(core_tests PRIVATE xm_core xm_unreal xm_cry xm_red3 xm_red4 xm_memory xm_chrome xm_pack xm_store)
target_compile_definitions(core_tests PRIVATE NOMINMAX)
target_include_directories(core_tests PRIVATE sdk)
# Its tests become one function in Release: their variables together pass the 1 MB a program gets.
target_link_options(core_tests PRIVATE /STACK:8388608)
add_test(NAME core COMMAND core_tests)

add_executable(input_tests tests/input_tests.cpp src/host/iat.cpp src/host/input_guard.cpp src/host/log.cpp)
target_link_libraries(input_tests PRIVATE xm_core dxguid xinput delayimp)
target_compile_definitions(input_tests PRIVATE NOMINMAX)
target_include_directories(input_tests PRIVATE sdk)
target_link_options(input_tests PRIVATE /DELAYLOAD:XINPUT1_4.dll) # an import bound at its first call, as an engine's gamepad is
add_test(NAME input COMMAND input_tests)

# A game-like D3D11 swapchain for the ASI: host_d3d11 Pausewand.asi shot.bmp.
add_executable(host_d3d11 tests/host_d3d11/main.cpp)
target_compile_definitions(host_d3d11 PRIVATE UNICODE NOMINMAX)
target_link_libraries(host_d3d11 PRIVATE d3d11 dxgi)

add_executable(host_d3d12 tests/host_d3d12/main.cpp src/host/nav_input.cpp)
target_compile_definitions(host_d3d12 PRIVATE PAUSEWAND_VERSION="${PROJECT_VERSION}")
target_compile_definitions(host_d3d12 PRIVATE UNICODE)
target_link_libraries(host_d3d12 PRIVATE xm_view d3d12 dxgi xinput)
