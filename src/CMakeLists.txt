# GT3 PC: the game, the engine, the platform layer and the executable.

# PC (Vita, docs/vita.md): the PS Vita build (VitaSDK's toolchain sets VITA;
# GT3PC_TARGET_VITA builds the same targets with another ARM compiler, for
# checking) has targets of its own.
if(VITA OR GT3PC_TARGET_VITA)
    include(${GT3PC_ROOT}/cmake/vita.cmake)
    return()
endif()

# Options shared by the decompiled code (game and kept engine files):
# /FI: MSVC spellings of the decomp's GNU C++ and the C library mapping
# (include/pc_prelude.h); /permissive: pre-standard C++ in places (the egcs
# dialect); /bigobj: a few translation units are large;
# /Zc:threadSafeInit-: function-local statics without the C++11 guard (its
# lock would deadlock when the game scheduler switches threads inside a
# static's constructor; one game thread runs at a time, as on the EE).
set(GT3_DECOMP_OPTIONS /FI${GT3PC_ROOT}/include/pc_prelude.h /permissive /bigobj /EHsc /W0 /Zc:threadSafeInit-)

# ---- the game: the decompiled C++ of src/game --------------------------------
file(GLOB_RECURSE GT3_GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/game/*.cpp)
# Files still being ported (VU0 / MMI inline assembly): none left (the
# rewritten asm: docs/asm.md).
set(GT3_GAME_PENDING
)
foreach(f ${GT3_GAME_PENDING})
    list(REMOVE_ITEM GT3_GAME_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/game/${f})
endforeach()

add_library(gt3_game OBJECT ${GT3_GAME_SOURCES})
target_include_directories(gt3_game PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_compile_options(gt3_game PRIVATE ${GT3_DECOMP_OPTIONS})
target_compile_definitions(gt3_game PRIVATE GT3_PC=1)

# ---- the engine: Polyphony's libraries, kept where portable --------------------
# The portable C++ of src/engine compiles as the game does; the hardware
# parts (graphics, IOP clients, movies, sound output, memory card, pads) are
# the native replacements under src/engine/*/native and src/platform.
include(${CMAKE_CURRENT_SOURCE_DIR}/engine/sources.cmake)   # GT3_ENGINE_SOURCES
add_library(gt3_engine OBJECT ${GT3_ENGINE_SOURCES})
target_include_directories(gt3_engine PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_compile_options(gt3_engine PRIVATE ${GT3_DECOMP_OPTIONS})
target_compile_definitions(gt3_engine PRIVATE GT3_PC=1)

# ---- the platform layer -------------------------------------------------------
add_library(gt3_platform STATIC
    platform/log.cpp
    platform/pc_libc.cpp
    platform/paths.cpp
    platform/settings.cpp
    platform/language.cpp
    platform/scheduler.cpp
    platform/ee_kernel.cpp
    platform/window.cpp
    platform/disc.cpp
    platform/host_file.cpp
    # the game files read straight from a disc image (the launcher's Play from
    # disc...): the launcher's own readers of the image and its volume
    platform/disc_image.cpp
    launcher/iso9660.cpp
    launcher/chd_image.cpp
    launcher/volume.cpp
    launcher/inflate.cpp
    launcher/util.cpp
    platform/file_alert.cpp
    platform/pc_time.cpp
    platform/pad_pc.cpp
    platform/gamepad.cpp
    platform/input_map.cpp
    platform/wheel.cpp
    platform/wheel_ffb.cpp
    platform/joy_names.cpp
    platform/clutch_input.cpp
    platform/debug_camera.cpp
    platform/memcard.cpp
    platform/save_folders.cpp
    platform/heap_arena.cpp
    platform/memstat.cpp
    platform/gpu.cpp
    platform/frame_monitor.cpp
    platform/frame_step.cpp
    platform/overlay.cpp
    platform/overlay_font.cpp
    platform/osd.cpp
    platform/hotkey_hint.cpp
    platform/song_osd.cpp
    platform/cockpit_osd.cpp
    platform/challenge_osd.cpp
    platform/texture_menu.cpp
    platform/sample_prof.cpp
    platform/settings_menu.cpp
    platform/system_menu.cpp
    platform/audio.cpp
    platform/audio_ks.cpp
    platform/crash.cpp
    platform/gcf_tables.cpp
    platform/param_db.cpp
    platform/param_schema.cpp
    platform/sqlite_file.cpp
    platform/play_time.cpp
    platform/png_image.cpp
    platform/screenshot.cpp
    # PC (2026-11-16): the interface's languages (the catalogues: resources of
    # each executable, cmake/languages.cmake)
    platform/ui_text.cpp
)
target_include_directories(gt3_platform PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_link_libraries(gt3_platform PUBLIC winmm d3d11 dxgi d3dcompiler dbghelp windowscodecs)

# ---- the controllers: SDL3, delay-loaded (cmake/sdl3.cmake) -----------------------
include(${GT3PC_ROOT}/cmake/sdl3.cmake)
target_link_libraries(gt3_platform PUBLIC gt3_sdl3)

# ---- the game configs' and the database folder's tables: SQLite, a static
# library (cmake/sqlite.cmake) ----------------------------------------------------
include(${GT3PC_ROOT}/cmake/sqlite.cmake)
target_link_libraries(gt3_platform PUBLIC gt3_sqlite)

# ---- disc images stored as CHD files (PC 2026-11-23): libchdr, a static
# library (cmake/chd.cmake; src/launcher/chd_image.*) ----------------------------
include(${GT3PC_ROOT}/cmake/chd.cmake)
target_link_libraries(gt3_platform PUBLIC gt3_chd)

# ---- the sound: the native SPU2 / BGM player (standard C++, its own options:
# not the decomp's prelude, guarded statics) and the output above (kernel
# streaming, WASAPI) ------------------------------------------------------------
add_subdirectory(engine/sound/native)
target_link_libraries(gt3_platform PUBLIC gt3_sound_native ole32 avrt setupapi ksuser)

# ---- the movies: the native MPEG-2 / IPU decoder and the movie services
# (standard C++, not the decomp's prelude; docs/movies.md) ------------------------
include(${CMAKE_CURRENT_SOURCE_DIR}/engine/media/native/sources.cmake)
add_library(gt3_media STATIC ${GT3_MEDIA_NATIVE_SOURCES} ${GT3_MEDIA_SERVICE_SOURCES})
target_include_directories(gt3_media PUBLIC ${GT3PC_ROOT}/src)
target_link_libraries(gt3_media PUBLIC gt3_platform gt3_sound_native)

# ---- the renderer: pgl's native side on Direct3D 11 - the command lists, the
# GS state executor, render targets, the VRAM registry and texture decoding
# (gstex), the VU1 model decoder (gt3vif), pgl_math (standard C++, not the
# decomp's prelude; docs/renderer.md) ------------------------------------------------
add_library(gt3_render STATIC
    engine/pgl/native/pgl_render.cpp
    engine/pgl/native/pgl_exec.cpp
    engine/pgl/native/pgl_targets.cpp
    engine/pgl/native/pgl_textures.cpp
    engine/pgl/native/pgl_host_image.cpp
    engine/pgl/native/pgl_movie.cpp
    engine/pgl/native/pgl_vfont.cpp
    engine/pgl/native/pgl_flicker.cpp
    engine/pgl/native/pgl_capture.cpp
    engine/pgl/native/pgl_models.cpp
    engine/pgl/native/pgl_d3d.cpp
    engine/pgl/native/pgl_queue.cpp
    engine/pgl/native/pgl_prewarm.cpp
    engine/pgl/native/pgl_texrepl.cpp
    engine/pgl/native/pgl_math.cpp
    engine/pgl/native/pgl_state_gs.cpp
    engine/pgl/native/pgl_state_prim.cpp
    engine/pgl/native/gs_tex1.cpp
    engine/pgl/native/gs_tex_decode.cpp
    engine/pgl/native/gs_tex_format.cpp
    engine/pgl/native/gs_tex_layout.cpp
    engine/pgl/native/gs_tex_space.cpp
    engine/pgl/native/gs_imgs.cpp
    engine/pgl/native/vif_model.cpp
)
target_include_directories(gt3_render PUBLIC ${GT3PC_ROOT}/src)
target_link_libraries(gt3_render PUBLIC gt3_platform dbghelp dwrite)

# ---- the executable -------------------------------------------------------------
add_executable(gt3pc WIN32
    main/main.cpp
    main/static_inits.cpp
    main/gt3pc.rc
    $<TARGET_OBJECTS:gt3_game>
    $<TARGET_OBJECTS:gt3_engine>
)
target_include_directories(gt3pc PRIVATE ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src ${CMAKE_CURRENT_SOURCE_DIR}/main)
target_link_libraries(gt3pc PRIVATE gt3_platform gt3_media gt3_render)
target_link_options(gt3pc PRIVATE /LARGEADDRESSAWARE)
# PC (2026-11-16): the interface's languages, lang/*.po (platform/ui_text.h)
include(${GT3PC_ROOT}/cmake/languages.cmake)
gt3pc_languages(gt3pc)
add_custom_command(TARGET gt3pc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GT3PC_SDL3_DLL} $<TARGET_FILE_DIR:gt3pc>)
# PC (2026-11-23): the third-party software's licence texts, licences\ beside
# the executables (SDL3, SQLite, libchdr and what it carries)
include(${GT3PC_ROOT}/cmake/licences.cmake)
gt3pc_licences(gt3pc)
add_subdirectory(launcher)
