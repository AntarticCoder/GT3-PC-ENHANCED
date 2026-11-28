/* display.cpp - the PS Vita's screen (display.h): vitaGL over GXM, on which
 * the Vita renderer (src/engine/pgl/vita, gsr_gpu.h) draws.
 *
 * vitaGL takes its memory pools from what the C library's heap leaves
 * (vita/main.cpp _newlib_heap_size_user): the render targets (the GS's
 * buffers, 640 x 448 and smaller, RGBA8 with a depth buffer) and the
 * decoded textures - some tens of MB.  Its shaders are compiled on the
 * console by the system's compiler, libshacccg.suprx, which the user
 * extracts once (docs/vita.md "Installing"). */
#include "platform/vita/display.h"

#include "engine/pgl/vita/gsr_gpu.h"
#include "platform/log.h"

#include <vitaGL.h>

namespace vita_display {
namespace {

bool g_up = false;

void swap()
{
    vglSwapBuffers(GL_FALSE);
}

} // namespace

bool init()
{
    if (g_up)
        return true;
    /* no legacy (immediate mode) pool; 8 MB of the RAM left to the system;
     * no multisampling: the GS's own pixels */
    if (!vglInitExtended(0, kWidth, kHeight, 8 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE)) {
        pclog::write("display: vitaGL could not start");
        return false;
    }
    glViewport(0, 0, kWidth, kHeight);
    /* the shader variants compiled once, kept for the next runs (the GS
     * pipeline's are built as the game first needs them) */
    vglSetShaderCachePath("ux0:data/gt3pc/shader_cache/");
    if (!gsr::gpu::init()) {
        pclog::write("display: the renderer's shaders did not build (is libshacccg.suprx in ur0:data/?)");
        return false;
    }
    gsr::gpu::set_swap(&swap);
    gsr::gpu::present_black();
    g_up = true;
    return true;
}

void shutdown()
{
    /* (vitaGL has no end of its own: the process's exit frees its memory) */
    g_up = false;
}

} // namespace vita_display
