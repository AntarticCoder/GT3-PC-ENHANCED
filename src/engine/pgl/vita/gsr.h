/* gsr.h - the Vita renderer of pgl, internal (docs/vita.md "Renderer").
 *
 * pgl (the files of src/engine/pgl) records what its PS2 packets meant through
 * pgl_bridge.h, as for the PC renderer (src/engine/pgl/native, Direct3D
 * 11).  This one emulates the GS the way a PS2 emulator's hardware renderer
 * does, on a GPU of OpenGL ES 2's means (gsr_gpu.h):
 *   gsr_record.cpp  the bridge: the frame's command list, sub-lists, the
 *                   immediate transfers, presentation
 *   gsr_exec.cpp    the GS: registers, the GIF decoder, the vertex queue
 *                   and primitive assembly, the draw state (pgl_state_gs.h)
 *                   and its passes, batching, the effect recipes
 *   gsr_vu1.cpp     the VU1 programs in software: transform, the lighting
 *                   programs, the clipper, the projection, culling - what
 *                   the PC renderer's vs_vu1 / gs_vu1 shaders do
 *   gsr_vram.cpp    the GS's local memory (gs_tex_space.h), the uploads, the
 *                   Tex1 sets, the CLUT, the texture cache, the render
 *                   targets standing for the buffers drawn into
 *   gsr_gl.cpp      the GPU (gsr_gpu.h)
 * Native code (no prelude); one thread at a time. */
#ifndef GSR_H
#define GSR_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/pgl/native/pgl_bridge.h"
#include "engine/pgl/native/pgl_state_gs.h"
#include "engine/pgl/native/pgl_state_prim.h"
#include "engine/pgl/vita/gsr_gpu.h"

namespace gsr {

/* ======================================================================== */
/* Commands (as the PC renderer's, pgl_render.h)                            */
/* ======================================================================== */

enum CmdType : uint8_t {
    CMD_REGS, CMD_AD, CMD_TARGET, CMD_PRIM, CMD_GIF, CMD_STRIP, CMD_TRI16, CMD_MODEL, CMD_UPLOAD,
    CMD_TEX1_UPLOAD, CMD_READBACK, CMD_SUBCALL, CMD_PFX_COLOR, CMD_PFX_SPLIT, CMD_FLARE_QUERY,
    CMD_HALF_BLEND, CMD_DESIGN, CMD_LINE_WIDTH, CMD_TEX_SOURCE
};

struct CmdRegs   { uint64_t mask; uint64_t reg[13]; uint64_t gen[10]; };
struct CmdAd     { uint32_t addr; uint32_t pad; uint64_t value; };
struct CmdTarget { uint32_t base, fbw, psm; int32_t w, h; };
struct CmdPrim   { uint32_t prim, flags; int32_t n; /* GsVertex[n] follow */ };
struct CmdGif    { const void *data; uint32_t qwc, flags; };
struct CmdStrip  {
    PglrVu1 vu; uint32_t prim; const float *xyz; const float *st; const uint32_t *rgba;
    uint32_t constRgba; int32_t n; int32_t nStrips; uint32_t flags; uint8_t lengths[64];
};
struct CmdTri16  { PglrVu1 vu; uint32_t prim; const int16_t *xyzw; const int16_t *st; const uint32_t *rgba;
                   int32_t nTris; uint32_t flags; };
struct CmdModel  { PglrVu1 vu; PglrModelPart part; uint32_t flags; };
struct CmdUpload { uint32_t dbp, dbw, dpsm; int32_t dx, dy, w, h; const void *data; };
/* (+ the set's header, register blocks and upload records copied: copyBytes) */
struct CmdTex1   { const void *img; uint32_t vramBase; uint32_t copyBytes; };
struct CmdTexSource { const void *img; uint32_t vramBase; uint64_t tex0; uint32_t copyBytes; };
struct CmdReadback {
    uint32_t sbp, sbw, spsm; int32_t sx, sy, w, h; void *dst;
    PglrReadbackFunc cb; uint32_t madr, arg; uint32_t flare;
};
struct CmdSubcall { const void *key; };
struct CmdPfxColor { uint32_t src, dst, fbw; int32_t w, h; uint32_t colR, colG, colB; uint8_t curve[768]; };
struct CmdPfxSplit { uint32_t src, r, g, b; int32_t w, h; };
struct CmdHalfBlend { int32_t begin; uint32_t base, fbw, psm; int32_t w, h; };
struct CmdDesign { float kx, ky; };
struct CmdLineWidth { float px; };

/* A command list: commands in record order, each 16-byte aligned. */
class CmdList {
public:
    void *add(CmdType t, size_t bytes);
    void clear() { data_.clear(); offs_.clear(); }
    size_t size() const { return offs_.size(); }
    CmdType type(size_t i) const { return (CmdType)data_[offs_[i]]; }
    const void *payload(size_t i) const { return &data_[offs_[i] + 16]; }
    bool empty() const { return offs_.empty(); }

private:
    std::vector<uint8_t> data_;
    std::vector<uint32_t> offs_;
};

/* (gsr_record.cpp) a recorded sub-list by its header, null when none */
const CmdList *sub_list(const void *key);

/* Logs once per key. */
void log_once(const char *key, const char *fmt, ...);

/* ======================================================================== */
/* The GS (gsr_exec.cpp)                                                    */
/* ======================================================================== */

void exec_init();
void exec_list(const CmdList &list, int depth = 0);
/* the frame's end: what is batched drawn */
void exec_flush();

/* The VU1's output into the GS: PRIM set (the program's GIF tag has PRE),
 * the draw state taken, then triangles of GS window vertices (n / 3; the
 * colour of flat ones already the kicking vertex's). */
void exec_vu1_begin(uint32_t prim);
/* The draw state's view of the current target the VU1 projects into: the
 * XYOFFSET (12.4), the Z format, the texture's 2^TW / 2^TH (1 untextured),
 * whether it is textured / Gouraud. */
struct Vu1View {
    float ofx = 0, ofy = 0;     /* XYOFFSET in pixels */
    uint8_t zpsm = 0;
    float texW = 1, texH = 1;
    bool tme = false, iip = true, fge = false;
    bool skip = true;           /* nothing drawn (no target, no pass) */
};
const Vu1View &exec_vu1_view();
void exec_vu1_triangles(const gpu::Vertex *v, int n);

/* ======================================================================== */
/* The software VU1 (gsr_vu1.cpp)                                          */
/* ======================================================================== */

void vu1_strip(const CmdStrip &c);
void vu1_tri16(const CmdTri16 &c);
void vu1_model(const CmdModel &c);
/* the meshes of the VifModels (decoded at first draw, again when written) */
void vu1_model_written(const void *model);
void vu1_end_frame();

/* ======================================================================== */
/* Local memory, textures, targets (gsr_vram.cpp)                           */
/* ======================================================================== */

/* A render target: the GPU's picture of the GS buffer at base (blocks). */
struct Target {
    uint32_t base = 0;
    uint32_t fbw = 0;           /* 64-pixel units */
    uint32_t psm = 0;
    int w = 0, h = 0;           /* GS pixels (= the GPU target's: GS resolution) */
    gpu::Target *gpu = nullptr;
    uint64_t lastFrame = 0;
    bool written = false;       /* drawn into since made (else its VRAM is the truth) */
};

void vram_init();
/* A host -> local transfer (BITBLTBUF / TRXPOS / TRXREG, pglr_upload, a
 * GIF IMAGE block). */
void vram_upload(uint32_t dbp, uint32_t dbw, uint32_t dpsm, int dx, int dy, int w, int h, const void *data,
                 size_t bytes);
/* A Tex1 set's uploads (pglr_tex1_upload; copy: the set's header, register
 * blocks and upload records as recorded, null: read from img now). */
void vram_tex1_upload(const void *img, uint32_t vramBase, const void *copy);
/* pglr_texture_source (copy as above; img null: the textures are VRAM's again) */
void vram_texture_source(const void *img, uint32_t vramBase, uint64_t tex0, const void *copy);
/* A TEX0 / TEX2 write with CLD (the GS's CLUT load). */
void vram_clut_load(uint64_t tex0, uint64_t texclut);
/* The sampler of a draw's texture (TEX0 / TEX1 / CLAMP / TEXA); `into`, the
 * target drawn into (its own picture is read through a copy). */
bool vram_texture(uint64_t tex0, uint64_t tex1, uint64_t clamp, uint64_t texa, Target *into, gpu::Sampler &out);

/* The target of the buffer at base (FRAME: fbw, psm), made or grown to
 * hold minW x minH. */
Target *target_for(uint32_t base, uint32_t fbw, uint32_t psm, int minW, int minH);
Target *target_find(uint32_t base);
/* CMD_TARGET: the buffer's size (w < 0: freed). */
void target_size(uint32_t base, uint32_t fbw, uint32_t psm, int w, int h);
/* gs_download_image */
void vram_readback(const CmdReadback &r);
/* pfx_split_rgb_planes: the frame's channels into the planes' top bytes */
void vram_split_planes(const CmdPfxSplit &c);
/* A CT32 pixel of the memory (the flare strip's texels: gsr_vu1.cpp). */
uint32_t vram_read32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
void vram_end_frame(uint64_t frame);
uint64_t frame_number();

/* Presentation (gsr_exec.cpp): the buffer at fbBlock's rectangle (dx, dy,
 * dw, dh) on the screen; aspect the frame's picture aspect (0: 4:3). */
void present(uint32_t fbBlock, uint32_t psm, uint32_t fbw, int dx, int dy, int dw, int dh, float aspect);

} /* namespace gsr */

#endif /* GSR_H */
