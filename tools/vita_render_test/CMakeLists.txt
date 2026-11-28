# vita_render_test: the PS Vita renderer (src/engine/pgl/vita) on a Linux
# host's OpenGL ES 2 (Mesa, EGL without a window), its pictures checked
# against the GS's arithmetic (main.cpp).  Linux only: on Windows (the
# tools build, GT3PC_BUILD_TOOLS) it is skipped.
#
#   cmake -S tools/vita_render_test -B build-rtest && cmake --build build-rtest
#   build-rtest/vita_render_test
cmake_minimum_required(VERSION 3.25)
project(vita_render_test LANGUAGES CXX)

if(WIN32 OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

get_filename_component(GT3PC ${CMAKE_CURRENT_LIST_DIR}/../.. ABSOLUTE)
find_library(GT3_EGL EGL REQUIRED)
find_library(GT3_GLES GLESv2 REQUIRED)
set(N ${GT3PC}/src/engine/pgl/native)
set(V ${GT3PC}/src/engine/pgl/vita)
add_executable(vita_render_test
    main.cpp
    ${V}/gsr_gl.cpp ${V}/gsr_record.cpp ${V}/gsr_exec.cpp ${V}/gsr_vram.cpp ${V}/gsr_vu1.cpp
    ${N}/pgl_state_gs.cpp ${N}/pgl_state_prim.cpp ${N}/pgl_math.cpp
    ${N}/gs_tex_space.cpp ${N}/gs_tex_layout.cpp ${N}/gs_tex_decode.cpp ${N}/gs_tex_format.cpp ${N}/gs_tex1.cpp
    ${N}/vif_model.cpp
    ${GT3PC}/src/platform/log.cpp)
set_target_properties(vita_render_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_include_directories(vita_render_test PRIVATE ${GT3PC}/include ${GT3PC}/src)
target_link_libraries(vita_render_test PRIVATE ${GT3_EGL} ${GT3_GLES} pthread)
