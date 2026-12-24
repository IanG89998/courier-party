cmake_minimum_required(VERSION 3.25)
project(NVCoop LANGUAGES C CXX)

# The program that records the game's window is a 64-bit one, built apart (preset x64-video); all else is 32-bit.
option(NVCOOP_VIDEO "Build only NVCoopVideo.exe" OFF)
if(NVCOOP_VIDEO)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "NVCoopVideo.exe is a 64-bit program: configure with the x64-video preset.")
    endif()
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_executable(NVCoopVideo WIN32 src/video/main.cpp src/coop/video.cpp)
    target_include_directories(NVCoopVideo PRIVATE src)
    target_compile_definitions(NVCoopVideo PRIVATE NOMINMAX)
    target_compile_options(NVCoopVideo PRIVATE /W4 /utf-8 /EHsc)
    target_link_libraries(NVCoopVideo PRIVATE d3d11 dxgi mfplat mfreadwrite mfuuid mf windowsapp)
    return()
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "New Vegas is a 32-bit game: configure with the x86 preset (-A Win32).")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The C++ runtime is built in, so the plugin works on PCs without Visual Studio (a debug build otherwise needs
# its debug runtime DLLs).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Optional: copy the built plugin into the game after each build.
# Set it in your own CMakeUserPresets.json (not committed), e.g. ".../Fallout New Vegas".
set(GAME_DIR "" CACHE PATH "Fallout New Vegas folder to copy the plugin into")

set(XNVSE ${CMAKE_SOURCE_DIR}/external/xNVSE)

# ENet: reliable networking over UDP
file(GLOB ENET_SOURCES ${CMAKE_SOURCE_DIR}/external/enet/*.c)
add_library(enet STATIC ${ENET_SOURCES})
target_include_directories(enet PUBLIC ${CMAKE_SOURCE_DIR}/external/enet/include)
target_compile_definitions(enet PRIVATE _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS)
target_link_libraries(enet PUBLIC ws2_32 winmm)

# Core: everything that works without the game (shared by the plugin, tools and tests)
add_library(nvcoop_core STATIC
    src/log.cpp
    src/config.cpp
    src/net/protocol.cpp
    src/net/session.cpp
    src/net/steam_session.cpp
    src/coop/coop.cpp
    src/coop/containers.cpp
    src/coop/doors.cpp
    src/coop/objects.cpp
    src/coop/mods.cpp
    src/coop/mod_transfer.cpp
    src/coop/sha256.cpp
    src/coop/quests.cpp
    src/coop/smoothing.cpp
    src/coop/world_items.cpp
    src/coop/desync.cpp
    src/coop/chat.cpp
    src/coop/marks.cpp
    src/coop/mark_files.cpp
    src/coop/video.cpp
    src/coop/recorder.cpp
    src/coop/voice.cpp
    src/coop/game_mode.cpp
    src/coop/steer.cpp
    src/dev/inspect_text.cpp
    src/dev/lab_channel.cpp
    src/game/hook_code.cpp
)
target_include_directories(nvcoop_core PUBLIC src)
target_compile_definitions(nvcoop_core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
# Test hooks (two game copies on one PC, extra console commands for test scripts). Off in normal builds. PUBLIC: the
# settings struct must have the same layout in every target.
option(NVCOOP_LAB "Build the test hooks" OFF)
if(NVCOOP_LAB)
    target_compile_definitions(nvcoop_core PUBLIC NVCOOP_LAB)
endif()
target_compile_options(nvcoop_core PUBLIC /W3 /utf-8)
target_link_libraries(nvcoop_core PUBLIC enet)
# Compile the standard and external headers once instead of in every file, and several files at a time. CMake adds the
# precompiled header to each file's dependencies, so a change to it, to a header in it or to a compile option rebuilds.
target_compile_options(nvcoop_core PRIVATE /MP)
target_precompile_headers(nvcoop_core PRIVATE src/pch/core.h)

# The plugin the game loads
add_library(NVCoop SHARED
    src/main.cpp
    src/linked_saves.cpp
    src/teleporter.cpp
    src/downed.cpp
    src/chat_voice.cpp
    src/mark_key.cpp
    src/video.cpp
    src/recorder_rows.cpp
    src/quick_start.cpp
    src/crash.cpp
    src/memory_watch.cpp
    src/dll_blocker.cpp
    src/dev/second_copy.cpp
    src/dev/dump_game.cpp
    src/dev/commands.cpp
    src/dev/reg_watch.cpp
    src/speech.cpp
    src/voice_out.cpp
    src/display.cpp
    src/video_textures.cpp
    src/game/game.cpp
    src/game/scripts.cpp
    src/game/hooks.cpp
    src/game/popups.cpp
    src/game/pickpocket.cpp
    src/game/say_hooks.cpp
    src/game/host_npcs.cpp
    src/game/looks.cpp
    src/game/commands.cpp
    src/game/lockers.cpp
    src/game/escape_menu.cpp
    src/game/level_up.cpp
    src/game/perk_menu.cpp
    src/game/remove_all_items.cpp
    src/game/reload_guard.cpp
    src/game/helmet_guard.cpp
    src/game/cell_lock.cpp
    src/game/light_queue_guard.cpp
    src/game/navmesh_guard.cpp
    src/game/ground_guard.cpp
    src/game/attach_lock.cpp
    src/game/own_body.cpp
    src/game/weapon_wish.cpp
    src/game/follower_guard.cpp
    src/game/move_guard.cpp
    src/game/region_guard.cpp
    src/game/combat_group_guard.cpp
    src/game/copy_guard.cpp
    src/game/add_loop_guard.cpp
    src/game/queue_loop_guard.cpp
    src/game/model_loading.cpp
    src/game/list_shrink_guard.cpp
    src/game/door_guards.cpp
    src/game/body_swap_guard.cpp
    src/game/weapon_guard.cpp
    src/game/body_guard.cpp
    src/game/idle_guard.cpp
    src/game/walk_guard.cpp
    src/game/patrol_guard.cpp
    src/game/swim_table.cpp
    src/game/script_guard.cpp
    src/game/cell_wait.cpp
    src/game/task_cancel.cpp
    src/game/vertex_buffers.cpp
    src/game/texture_table.cpp
    src/game/talk_end.cpp
    src/game/device_back.cpp
    src/game/purge_guard.cpp
    src/game/phys_watch.cpp
    src/game/physics_check.cpp
    src/game/heap_guard.cpp
    src/game/load_level.cpp
    src/game/physics_guard.cpp
    src/game/sweep_check.cpp
    src/game/task_watch.cpp
    src/game/water_list.cpp
    src/game/physics_list.cpp
    src/game/child_finished.cpp
    src/game/engine_guards.cpp
    src/game/standins.cpp
    src/game/disguise.cpp
    src/game/npcs.cpp
    src/game/far_cells.cpp
    src/game/area_warp.cpp
    src/game/built_cells.cpp
    src/game/form_ids.cpp
    src/game/far_interior.cpp
    src/game/second_world.cpp
    src/game/scene_graph.cpp
    src/game/shot_world.cpp
    src/game/npc_takes.cpp
    src/game/copy_doors.cpp
    src/game/load_items.cpp
    src/game/doors.cpp
    src/game/locks.cpp
    src/game/objects.cpp
    src/game/terminals.cpp
    src/game/activations.cpp
    src/game/mines.cpp
    src/game/companions.cpp
    src/game/onlookers.cpp
    src/game/witnesses.cpp
    src/game/shop_stock.cpp
    src/game/dialogue.cpp
    src/game/steam.cpp
    src/game/sleepwait.cpp
    src/game/containers.cpp
    src/game/items.cpp
    src/game/havok.cpp
    src/game/ragdoll.cpp
    src/game/body_sync.cpp
    src/game/quests.cpp
    src/game/script_vars.cpp
    src/game/friend_progress.cpp
    src/game/box_answers.cpp
    src/game/gates.cpp
    src/game/party_items.cpp
    src/game/screen.cpp
    src/game/triggers.cpp
    src/game/progress.cpp
    src/game/mover.cpp
    src/game/inspector.cpp
    src/game/mirror.cpp
    src/game/puppet.cpp
    src/exports.def
)
target_include_directories(NVCoop PRIVATE ${XNVSE} ${XNVSE}/nvse ${XNVSE}/nvse/nvse)
target_compile_definitions(NVCoop PRIVATE RUNTIME RUNTIME_VERSION=0x040020D0 _WINDOWS _USRDLL)
if(NVCOOP_LAB)
    target_sources(NVCoop PRIVATE
        src/dev/test_window.cpp
        src/dev/test_documents.cpp
        src/dev/test_mute.cpp
        src/dev/focus_input.cpp
        src/dev/mem_map.cpp
        src/dev/heap_watch.cpp
        src/dev/half_loaded.cpp
        src/dev/floor_watch.cpp
        src/dev/video_watch.cpp
        src/dev/talk_lab.cpp)
    target_link_libraries(NVCoop PRIVATE ole32 dxguid)   # test_mute (COM), focus_input (DirectInput)
endif()
target_compile_options(NVCoop PRIVATE /FInvse/prefix.h /MP)
target_precompile_headers(NVCoop PRIVATE src/pch/plugin.h)
target_link_libraries(NVCoop PRIVATE nvcoop_core dbghelp psapi)
# A map file (build/<config>/NVCoop.map) turns addresses in crash dumps into our function names.
target_link_options(NVCoop PRIVATE /MAP)

if(GAME_DIR)
    add_custom_command(TARGET NVCoop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GAME_DIR}/Data/NVSE/Plugins"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:NVCoop> "${GAME_DIR}/Data/NVSE/Plugins/"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GAME_DIR}/Data/MCM"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/data/MCM/NVCoop.json" "${GAME_DIR}/Data/MCM/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/textures" "${GAME_DIR}/Data/Textures"
        COMMENT "Copying NVCoop.dll into the game")
endif()

# Fake friend: pretend second player for testing on one PC
add_executable(fakefriend tools/fakefriend/main.cpp)
target_link_libraries(fakefriend PRIVATE nvcoop_core)
if(NVCOOP_LAB)
    set_target_properties(fakefriend PROPERTIES EXCLUDE_FROM_ALL ON)   # a lab build makes the DLL and the unit tests; release makes this too
endif()

# Tests
enable_testing()
add_executable(nvcoop_tests tests/test_main.cpp)
target_link_libraries(nvcoop_tests PRIVATE nvcoop_core iphlpapi)
add_test(NAME nvcoop_tests COMMAND nvcoop_tests)
