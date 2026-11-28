/* display.h - the PS Vita's screen (docs/vita.md, "Renderer").
 *
 * The Vita's counterpart of platform/gpu.h (Direct3D 11's device and swap
 * chain): the GXM context, the 960 x 544 display buffers and their flips,
 * on which the pgl renderer's Vita back end draws.  Phase 2 of the port
 * implements it (display.cpp); main.cpp starts it where WinMain starts
 * gpu::init. */
#pragma once

namespace vita_display {

/* The GXM context and the display buffers; false (with a message in the
 * log) when the GPU could not be set up. */
bool init();
void shutdown();

/* The screen's size in pixels (960 x 544). */
constexpr int kWidth = 960;
constexpr int kHeight = 544;

} // namespace vita_display
