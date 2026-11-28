/* gsr_gpu.h - the GPU under the Vita renderer (docs/vita.md "Renderer").
 *
 * The Vita renderer (gsr_*) emulates the GS the way the PS2's own chain
 * fed it: every primitive - pgl's 2D, the GIF blocks, the VU1 draws after
 * the software VU1 (gsr_vu1.cpp) - arrives here as GS window vertices with
 * the GS's draw state, and is drawn into a texture standing for the GS
 * buffer it targets.  This interface is what the emulation needs of a GPU;
 * gsr_gl.cpp implements it over OpenGL ES 2 - vitaGL on the Vita, Mesa on a
 * development host (tools/vita_render_test).  No GL types here.
 *
 * Conventions (the same as the PC renderer's, docs/pgl.md "State mapping"):
 *   - a colour target is RGBA8, a channel byte b stored as b / 255 (the
 *     alpha too: the GS alpha byte, 0x80 = 1.0, is data);
 *   - a target's texel row y is the GS buffer's row y (no flip: the screen
 *     is flipped at presentation);
 *   - depth = Z / 2^bits of the Z format, tested GREATER / GEQUAL (the GS's
 *     Z grows towards the viewer), cleared to 0;
 *   - textures hold decoded GS texels (gs_tex_decode.h: alpha as the GS
 *     has it).
 * One thread at a time (the game's threads take turns: platform/scheduler.h). */
#ifndef GSR_GPU_H
#define GSR_GPU_H

#include <cstdint>

#include "engine/pgl/native/pgl_state_gs.h"

namespace gsr {
namespace gpu {

/* ---- Objects ------------------------------------------------------------ */

struct Texture;     /* a sampled RGBA8 image */
struct Target;      /* a colour target (its texture) with an optional depth buffer */

/* A w x h RGBA8 texture; pixels (w x h, rows of w) or null (undefined). */
Texture *texture_create(int w, int h, const uint32_t *pixels);
void     texture_update(Texture *t, int x, int y, int w, int h, const uint32_t *pixels);
void     texture_destroy(Texture *t);
int      texture_width(const Texture *t);
int      texture_height(const Texture *t);

/* A w x h colour target, cleared to 0. */
Target  *target_create(int w, int h);
void     target_destroy(Target *t);
/* The target's picture as a texture (drawing from it while drawing into it
 * reads what it held before the draw: see copy_of). */
Texture *target_texture(Target *t);
int      target_width(const Target *t);
int      target_height(const Target *t);
/* Gives the target a depth buffer (kept while its size holds); depth 0. */
void     target_attach_depth(Target *t);
bool     target_has_depth(const Target *t);
/* Copies a rectangle of one target into another (sizes may differ: drawn
 * stretched, nearest).  A target grown keeps its picture this way. */
void     target_copy(Target *from, int sx, int sy, int sw, int sh, Target *to, int dx, int dy, int dw, int dh);
/* The target's current picture in a texture of its own (the destination
 * reads: DATE, C = Ad, a texture of the target drawn into); valid until the
 * next copy_of of any target. */
Texture *copy_of(Target *t);

/* Rows [y, y + h) x [x, x + w) of the target as RGBA8 (GS row order). */
void     target_read(Target *t, int x, int y, int w, int h, uint32_t *out);
/* RGBA8 pixels written into the target (an upload into a buffer that is a
 * target: GS row order). */
void     target_write(Target *t, int x, int y, int w, int h, const uint32_t *pixels);

/* Fills a rectangle of the colour (the channels of mask: pgl::gs::WRITE_*)
 * and / or the depth (depth < 0: kept). */
void     target_fill(Target *t, int x, int y, int w, int h, uint32_t rgba, uint8_t mask, float depth);

/* ---- Draws ------------------------------------------------------------- */

/* A GS window vertex, as the GS rasterizes it: position in the target's
 * pixels (GS window coordinates: a primitive covers pixel (i, j) when the
 * GS's sample point (i, j) lies in it), depth 0..1, the texture coordinate
 * in texels times Q (STQ: S 2^TW Q, T 2^TH Q, Q; UV: texels, Q = 1), the
 * colour bytes, the fog coefficient 0..255.  The GS interpolates every
 * attribute linearly over the screen; so does the GPU here. */
struct Vertex {
    float x, y, z;
    float s, t, q;
    uint32_t rgba;
    float fog;
};

/* How a texture is sampled. */
struct Sampler {
    Texture *tex = nullptr;
    /* the texture's place in the GS texel space: texel (u, v) is the
     * texture's ((u - x0) / w, (v - y0) / h) */
    float x0 = 0, y0 = 0, w = 1, h = 1;
    bool linear = false;            /* TEX1 MMAG (the GS's bilinear) */
    bool repeatU = false, repeatV = false;  /* CLAMP REPEAT (else clamped to the texture's edge) */
};

/* Everything a draw's pixels go through (pgl::gs::DrawState as the GPU
 * takes it: the passes of the alpha test and of the blend split before). */
struct DrawParams {
    /* the texture function: TEX0 TFX / TCC, applied when tme */
    bool     tme = false;
    uint8_t  tfx = 0;
    bool     tcc = false;
    bool     fullColor = false;     /* PC's PRIM_FULL_COLOR: 0xFF = 1.0 in MODULATE */
    /* fog (PRIM FGE) */
    bool     fog = false;
    uint8_t  fogR = 0, fogG = 0, fogB = 0;
    /* the alpha test of this pass */
    pgl::gs::AlphaGate gate = pgl::gs::AlphaGate::None;
    pgl::gs::Compare   alphaFunc = pgl::gs::Compare::Always;
    uint8_t  aref = 0;
    /* FBA: 0x80 ORed into the alpha written */
    bool     fba = false;
    /* DATE: bit 7 of the destination alpha must be datm */
    bool     date = false, datm = false;
    /* SCANMSK.MSK (2: even rows not drawn, 3: odd rows) */
    uint8_t  scanmask = 0;
    /* What the shader writes: the colour premultiplied for the blend
     * (pgl::gs::ColorPremul), and in the alpha output either the GS's As
     * (alphaIsC false) or the blend's C (true: As / 128 or FIX / 128, the
     * blend's SRC_ALPHA - the GPU has no second output; see gsr_exec.cpp
     * draw_passes) */
    pgl::gs::ColorPremul premul = pgl::gs::ColorPremul::None;
    bool     cFix = false;          /* C = FIX (else As) */
    uint8_t  fix = 0;
    bool     alphaIsC = false;
    /* C = Ad by the shader (AdMode::Shader): ((A - B) Ad >> 7) + D from the
     * destination; adSel A | B << 2 | D << 6 */
    bool     blendAd = false;
    uint8_t  adSel = 0;
    /* the fixed-function blend: factors as pgl::gs::Blend's (SrcC / InvSrcC
     * taken as SRC_ALPHA / ONE_MINUS_SRC_ALPHA: alphaIsC); alphaBlend the
     * alpha channel's equation: false writes the shader's alpha (ONE, ZERO),
     * true keeps the destination's (ZERO, ONE) */
    bool     blend = false;
    pgl::gs::BlendFactor src = pgl::gs::BlendFactor::One, dst = pgl::gs::BlendFactor::Zero;
    pgl::gs::BlendOp op = pgl::gs::BlendOp::Add;
    /* channels written (pgl::gs::WRITE_*) */
    uint8_t  writeMask = pgl::gs::WRITE_RGBA;
    /* depth */
    bool     depthTest = false;
    pgl::gs::Compare depthFunc = pgl::gs::Compare::Always;
    bool     depthWrite = false;
    /* the scissor (target pixels, inclusive) */
    int      sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
};

/* Draws n / 3 triangles (pixel-centre rule as the GS's) into the target
 * with the sampler (ignored without tme). */
void draw(Target *t, const DrawParams &p, const Sampler &s, const Vertex *v, int n);

/* ---- Effects (the recipes of pgl_bridge.h, as fragment programs) -------- */

/* pfx_color_correction: dst = curve(src) through the saturation matrix
 * (columns colR / colG / colB, 0x80 = 1.0), RGB written, alpha kept; curve:
 * 256 entries of R, G, B. */
void pfx_color(Target *src, Target *dst, int w, int h, const uint8_t *curve,
               uint32_t colR, uint32_t colG, uint32_t colB);
/* The mean of the target and its copy (the half-strength draws' end,
 * pglr_half_blend): t = (t + copy) / 2 over (0, 0, w, h). */
void half_blend(Target *t, Texture *before, int w, int h);

/* ---- The screen -------------------------------------------------------- */

/* The screen's size (960 x 544 on the Vita). */
void screen_size(int *w, int *h);
/* Draws the rectangle (sx, sy, sw, sh) of the target over the screen's
 * rectangle (dx, dy, dw, dh), linear, the rest black; then shows it. */
void present(Target *t, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
void present_black();

/* Starts the GPU's objects (the GL context is the platform's: vitaGL's
 * vglInit on the Vita, the test's EGL context on a host); false when the
 * shaders do not build. */
bool init();
bool ready();
/* After present: shows the screen (vglSwapBuffers on the Vita; a host's
 * test sets its own, or none). */
void set_swap(void (*swap)());
/* The draws and the pixels drawn since the last call (statistics). */
void stats(uint32_t *draws, uint32_t *triangles);

} /* namespace gpu */
} /* namespace gsr */

#endif /* GSR_GPU_H */
