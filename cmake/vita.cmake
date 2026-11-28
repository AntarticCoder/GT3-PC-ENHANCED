# The PS Vita build of GT3 PC (docs/vita.md), included by src/CMakeLists.txt in
# place of the Windows targets.
#
# Configure with VitaSDK's toolchain (it sets VITA and VITASDK):
#
#   cmake -S . -B build-vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
#   cmake --build build-vita
#
# The port is under way: the targets below build every part ported so far -
# the game and the engine (all of the decompiled code), the platform layer's
# ported modules, the native sound, the movie decoder, the renderer's
# hardware-independent half.  The executable (eboot.bin, the .vpk) links once
# the remaining modules exist (docs/vita.md "Status"): GT3PC_VITA_EBOOT turns
# its target on.
#
# GT3PC_TARGET_VITA=ON (without VitaSDK) builds the same libraries with any
# 32-bit ARM GCC and the vita-headers (GT3PC_VITA_HEADERS: their include
# folder), a compile check where VitaSDK is not installed.

option(GT3PC_VITA_EBOOT "Link eboot.bin and the .vpk (needs the port's remaining modules: docs/vita.md)" OFF)
set(GT3PC_VITA_TITLE_ID "GTPC00003" CACHE STRING "The .vpk's title ID (nine characters: four letters, five digits)")
set(GT3PC_VITA_HEADERS "" CACHE PATH "vita-headers' include folder (GT3PC_TARGET_VITA without VitaSDK)")
# PC: the SQLite amalgamation's folder, in place of cmake/sqlite.cmake's
# download (a checkout without network access; its sqlite3.h is enough for
# the compile check).
set(GT3PC_VITA_SQLITE_DIR "" CACHE PATH "A folder holding sqlite3.h (and sqlite3.c) instead of the download")
# vitaGL's headers (vitaGL.h, vitashark.h) for the compile check; VitaSDK has
# them installed (vdpm vitaGL) where its compiler looks.
set(GT3PC_VITA_GL_INCLUDE "" CACHE PATH "Folders holding vitaGL.h and vitashark.h (GT3PC_TARGET_VITA without VitaSDK)")

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR "The PS Vita build is made with GCC (VitaSDK's arm-vita-eabi-g++)")
endif()

# The Vita's CPU: a Cortex-A9 with NEON, hard float (VitaSDK's defaults; set
# here too for the compile check's compiler).
set(GT3_VITA_CPU_OPTIONS -mcpu=cortex-a9 -mfpu=neon -mthumb -mfloat-abi=hard)
if(VITA)
    set(GT3_VITA_DEFS)
else()
    # (the compile check: the Vita's macro, its headers)
    set(GT3_VITA_DEFS __vita__=1)
    if(GT3PC_VITA_HEADERS)
        include_directories(SYSTEM ${GT3PC_VITA_HEADERS})
    endif()
    if(GT3PC_VITA_GL_INCLUDE)
        include_directories(SYSTEM ${GT3PC_VITA_GL_INCLUDE})
    endif()
endif()
add_compile_options(${GT3_VITA_CPU_OPTIONS} -fno-strict-aliasing)
# (_GNU_SOURCE: newlib's POSIX 2008 and GNU names - strnlen, strcasecmp... -
# under the strict C++17 the project builds with)
add_compile_definitions(GT3_VITA=1 _GNU_SOURCE ${GT3_VITA_DEFS})

# ---- the game and the engine: the decompiled C++ ---------------------------------
# GCC reads the decomp's GNU C++ as written (the prelude maps the port's few
# MSVC runtime names: include/pc_prelude.h).  As on Windows (src/CMakeLists.txt
# GT3_DECOMP_OPTIONS): pre-standard C++ in places (-fpermissive, MSVC's
# /permissive), and function-local statics without the C++11 guard
# (-fno-threadsafe-statics, MSVC's /Zc:threadSafeInit-: its lock would
# deadlock when the game scheduler switches threads inside a static's
# constructor; one game thread runs at a time, as on the EE).
set(GT3_DECOMP_OPTIONS -include ${GT3PC_ROOT}/include/pc_prelude.h -fpermissive -fno-threadsafe-statics -w)

file(GLOB_RECURSE GT3_GAME_SOURCES CONFIGURE_DEPENDS ${GT3PC_ROOT}/src/game/*.cpp)
add_library(gt3_game OBJECT ${GT3_GAME_SOURCES})
target_include_directories(gt3_game PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_compile_options(gt3_game PRIVATE ${GT3_DECOMP_OPTIONS})
target_compile_definitions(gt3_game PRIVATE GT3_PC=1)
set_target_properties(gt3_game PROPERTIES CXX_EXTENSIONS ON)

include(${GT3PC_ROOT}/src/engine/sources.cmake)     # GT3_ENGINE_SOURCES
list(TRANSFORM GT3_ENGINE_SOURCES PREPEND ${GT3PC_ROOT}/src/)
add_library(gt3_engine OBJECT ${GT3_ENGINE_SOURCES})
target_include_directories(gt3_engine PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_compile_options(gt3_engine PRIVATE ${GT3_DECOMP_OPTIONS})
target_compile_definitions(gt3_engine PRIVATE GT3_PC=1)
set_target_properties(gt3_engine PROPERTIES CXX_EXTENSIONS ON)

# ---- SQLite (the game configs' and the parameter databases' tables) ---------------
if(GT3PC_VITA_SQLITE_DIR)
    add_library(gt3_sqlite INTERFACE)
    target_include_directories(gt3_sqlite INTERFACE ${GT3PC_VITA_SQLITE_DIR})
else()
    include(${GT3PC_ROOT}/cmake/sqlite.cmake)
endif()

# ---- the platform layer: the modules ported so far ---------------------------------
# (docs/vita.md "Status" lists what is left: the display, the input, the audio
# output, the host files, the memory cards, the interface's languages...)
set(P ${GT3PC_ROOT}/src/platform)
add_library(gt3_platform STATIC
    # ported (Windows and the Vita in one file each)
    ${P}/log.cpp
    ${P}/paths.cpp
    ${P}/pc_time.cpp
    ${P}/heap_arena.cpp
    ${P}/scheduler.cpp
    ${P}/settings.cpp
    ${P}/language.cpp
    ${P}/gcf_tables.cpp
    ${P}/sqlite_file.cpp
    # portable as they were
    ${P}/pc_libc.cpp
    ${P}/ee_kernel.cpp
    ${P}/param_schema.cpp
    ${P}/osd.cpp
    ${P}/overlay_font.cpp
    ${P}/hotkey_hint.cpp
    ${P}/challenge_osd.cpp
    ${P}/frame_step.cpp
    ${P}/debug_camera.cpp
    ${P}/clutch_input.cpp
    ${P}/wheel.cpp
    # ported over platform/compat (the Win32 they use, on POSIX)
    ${P}/host_file.cpp
    ${P}/memcard.cpp
    ${P}/save_folders.cpp
    ${P}/disc.cpp
    ${P}/param_db.cpp
    ${P}/ui_text.cpp
    ${P}/input_map.cpp
    ${P}/pad_pc.cpp
    ${GT3PC_ROOT}/src/launcher/inflate.cpp
    # the Vita's own (platform/compat: the Win32 the platform code uses, over
    # POSIX; platform/vita: the system's side, the screen, the controllers,
    # the sound output, the C library's paths, and the PC-only tools absent)
    ${P}/compat/ini.cpp
    ${P}/compat/utf.cpp
    ${P}/compat/win32_fs.cpp
    ${P}/vita/path_wrap.cpp
    ${P}/vita/display.cpp
    ${P}/vita/window_vita.cpp
    ${P}/vita/gamepad_vita.cpp
    ${P}/vita/audio_vita.cpp
    ${P}/vita/pacing_vita.cpp
    ${P}/vita/play_time_vita.cpp
    ${P}/vita/png_image_vita.cpp
    ${P}/vita/disc_image_none.cpp
    ${P}/vita/pc_only_vita.cpp
)
target_include_directories(gt3_platform PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_link_libraries(gt3_platform PUBLIC gt3_sqlite)

# ---- the native sound: the SPU2 model, its reverb, the BGM streams -----------------
add_subdirectory(${GT3PC_ROOT}/src/engine/sound/native ${CMAKE_BINARY_DIR}/sound_native)

# ---- the movies: the MPEG-2 / IPU decoder and the movie services over it; no
# MP4 movies yet (mp4_none.cpp: the PC's are Media Foundation's) ---------------------
include(${GT3PC_ROOT}/src/engine/media/native/sources.cmake)
set(MV ${GT3PC_ROOT}/src/engine/media/native)
add_library(gt3_media STATIC ${GT3_MEDIA_NATIVE_SOURCES}
    ${MV}/media_services.cpp ${MV}/mpg_service.cpp ${MV}/still_cache.cpp ${MV}/mp4_none.cpp)
target_include_directories(gt3_media PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)
target_link_libraries(gt3_media PUBLIC gt3_platform gt3_sound_native)

# ---- the renderer: the Vita's own (src/engine/pgl/vita: the GS emulated over
# vitaGL - its bridge, GS, software VU1, local memory and GPU), over the PC
# renderer's hardware-independent half (GS texture formats and layouts, the
# VU1 model decoder, the GS state, pgl_math) --------------------------------------------
set(R ${GT3PC_ROOT}/src/engine/pgl/native)
set(RV ${GT3PC_ROOT}/src/engine/pgl/vita)
add_library(gt3_render STATIC
    ${RV}/gsr_record.cpp
    ${RV}/gsr_exec.cpp
    ${RV}/gsr_vu1.cpp
    ${RV}/gsr_vram.cpp
    ${RV}/gsr_gl.cpp
    ${R}/gs_tex1.cpp
    ${R}/gs_tex_decode.cpp
    ${R}/gs_tex_format.cpp
    ${R}/gs_tex_layout.cpp
    ${R}/gs_tex_space.cpp
    ${R}/gs_imgs.cpp
    ${R}/vif_model.cpp
    ${R}/pgl_math.cpp
    ${R}/pgl_state_gs.cpp
    ${R}/pgl_state_prim.cpp
)
target_include_directories(gt3_render PUBLIC ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src)

# ---- the executable: eboot.bin and the .vpk ------------------------------------------
add_custom_target(gt3_vita_libraries ALL DEPENDS gt3_game gt3_engine gt3_platform gt3_sound_native gt3_media gt3_render)

if(GT3PC_VITA_EBOOT)
    if(NOT VITA)
        message(FATAL_ERROR "GT3PC_VITA_EBOOT needs VitaSDK's toolchain (vita_create_self, vita_create_vpk)")
    endif()
    include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
    add_executable(gt3pc
        ${P}/vita/main.cpp
        ${GT3PC_ROOT}/src/main/static_inits.cpp
        $<TARGET_OBJECTS:gt3_game>
        $<TARGET_OBJECTS:gt3_engine>
    )
    target_include_directories(gt3pc PRIVATE ${GT3PC_ROOT}/include ${GT3PC_ROOT}/src ${GT3PC_ROOT}/src/main)
    target_link_libraries(gt3pc PRIVATE gt3_render gt3_platform gt3_media gt3_sound_native
        # vitaGL (LGPL-3.0: docs/vita.md "Licences") and what it needs
        vitaGL vitashark SceShaccCgExt SceShaccCg_stub mathneon taihen_stub SceKernelDmacMgr_stub
        pthread SceCtrl_stub SceAudio_stub SceAppMgr_stub SceAppUtil_stub ScePower_stub SceRtc_stub
        SceDisplay_stub SceGxm_stub SceSysmodule_stub SceCommonDialog_stub SceTouch_stub SceMotion_stub
        SceKernelThreadMgr_stub SceLibKernel_stub m)
    # -q: the relocations vita-elf-create needs; --wrap: the C library's path
    # functions with Windows' '\' (platform/vita/path_wrap.cpp)
    set(GT3_VITA_WRAPPED fopen freopen open stat lstat mkdir rmdir opendir rename remove unlink access truncate)
    list(TRANSFORM GT3_VITA_WRAPPED PREPEND "-Wl,--wrap=")
    target_link_options(gt3pc PRIVATE -Wl,-q ${GT3_VITA_WRAPPED})
    vita_create_self(eboot.bin gt3pc UNSAFE)
    # the package: the LiveArea (8-bit PNGs: src/platform/vita/sce_sys) and the
    # interface's languages (ui_text.cpp reads app0:lang/<code>.po)
    set(SS ${GT3PC_ROOT}/src/platform/vita/sce_sys)
    set(GT3_VITA_FILES
        FILE ${SS}/icon0.png sce_sys/icon0.png
        FILE ${SS}/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
        FILE ${SS}/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
        FILE ${SS}/livearea/contents/template.xml sce_sys/livearea/contents/template.xml)
    file(GLOB GT3_VITA_PO ${GT3PC_ROOT}/lang/*.po)
    foreach(po ${GT3_VITA_PO})
        get_filename_component(name ${po} NAME)
        list(APPEND GT3_VITA_FILES FILE ${po} lang/${name})
    endforeach()
    vita_create_vpk(gt3pc.vpk ${GT3PC_VITA_TITLE_ID} eboot.bin
        VERSION 01.00
        NAME "Gran Turismo 3 A-Spec"
        ${GT3_VITA_FILES}
    )
endif()
