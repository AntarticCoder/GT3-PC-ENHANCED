/* gsr_record.cpp - the bridge of the Vita renderer (pgl_bridge.h; gsr.h).
 *
 * As the PC renderer's pgl_render.cpp: pgl's calls recorded into the
 * frame's command list (pointers read when it executes, as the PS2's DMA
 * read them), sub-lists recorded under their headers and replayed where
 * called, the list executed at the kick, the displayed buffer presented.
 * Execution is synchronous at the kick (the PC runs it on a thread of its
 * own; the Vita's cores are the game's). */
#include "engine/pgl/vita/gsr.h"

#include "engine/pgl/native/gs_tex_format.h"
#include "engine/pgl/native/pgl_vfont.h"
#include "platform/log.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>

namespace gsr {

void *CmdList::add(CmdType t, size_t bytes)
{
    const size_t at = data_.size();
    const size_t total = 16 + ((bytes + 15) & ~(size_t)15);
    data_.resize(at + total);
    data_[at] = (uint8_t)t;
    offs_.push_back((uint32_t)at);
    return &data_[at + 16];
}

namespace {

CmdList g_frame;                    /* the frame being recorded */
CmdList g_ready;                    /* the last recorded, waiting for its kick */
bool g_readyValid = false;
CmdList *g_rec = &g_frame;          /* where the calls go (the frame, or a sub-list) */
std::vector<CmdList *> g_recStack;
std::unordered_map<const void *, std::unique_ptr<CmdList>> g_subs;
std::vector<uint32_t> g_freedBlocks;
float g_frameAspect = 0.0f, g_readyAspect = 0.0f, g_menuAspect = 0.0f;
bool g_inited = false;
bool g_nextReadbackFlare = false;
std::set<std::string> g_logged;

struct Shown {
    bool valid = false;
    uint32_t block = 0, psm = 0, fbw = 0;
    int dx = 0, dy = 0, dw = 0, dh = 0;
    float aspect = 0.0f;
} g_shown;
bool g_displayOn = true;

/* the Tex1 set's header, register blocks and upload records (as the PC's
 * registry_tex1_copy: the executor reads them later; the game relinks a
 * set in place) */
struct RawTex1 {
    uint32_t magic, self, ptr08, size;
    uint16_t vramBase, vramSize, nTex, nXfer;
    uint32_t tex, xfer, ptrTable, clutAnim;
    uint8_t  unk28[8];
};
static_assert(sizeof(RawTex1) == 0x30, "Tex1Image header");

size_t tex1_copy_size(const void *img)
{
    if (img == nullptr)
        return 0;
    RawTex1 h;
    memcpy(&h, img, sizeof(h));
    return sizeof(RawTex1) + (h.tex != 0 ? (size_t)h.nTex * 0x28 : 0) + (h.xfer != 0 ? (size_t)h.nXfer * 0xC : 0);
}

void tex1_copy(const void *img, void *out)
{
    RawTex1 h;
    memcpy(&h, img, sizeof(h));
    uint8_t *o = static_cast<uint8_t *>(out);
    memcpy(o, &h, sizeof(h));
    o += sizeof(h);
    if (h.tex != 0) {
        memcpy(o, reinterpret_cast<const void *>((uintptr_t)h.tex), (size_t)h.nTex * 0x28);
        o += (size_t)h.nTex * 0x28;
    }
    if (h.xfer != 0)
        memcpy(o, reinterpret_cast<const void *>((uintptr_t)h.xfer), (size_t)h.nXfer * 0xC);
}

uint32_t tex1_base(const void *img)
{
    if (img == nullptr)
        return 0;
    RawTex1 h;
    memcpy(&h, img, sizeof(h));
    return h.vramBase & 0x3FFFu;
}

void ensure_init()
{
    if (g_inited)
        return;
    if (!gpu::ready() && !gpu::init())
        pclog::fatal("the renderer could not start (its shaders: gt3pc.log)");
    vram_init();
    exec_init();
    g_inited = true;
}

} // namespace

const CmdList *sub_list(const void *key)
{
    auto it = g_subs.find(key);
    return it == g_subs.end() ? nullptr : it->second.get();
}

void log_once(const char *key, const char *fmt, ...)
{
    if (!g_logged.insert(key).second)
        return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pclog::write("%s", buf);
}

} // namespace gsr

using namespace gsr;

extern "C" {

void pglr_init(void)
{
    ensure_init();
}

/* (32-bit ARM: 64-bit loads and stores are two words; the vblank handler's
 * counters go through a lock-free atomic of their own) */
uint64_t pglr_load64(const volatile uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}

void pglr_store64(volatile uint64_t *p, uint64_t v)
{
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}

void pglr_add64(volatile uint64_t *p, uint64_t v)
{
    __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}

uint64_t pglr_cycles(void)
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/* ---- Frames --------------------------------------------------------------- */

void pglr_begin_frame(void)
{
    g_frame.clear();
    g_rec = &g_frame;
    g_recStack.clear();
    g_frameAspect = 0.0f;
}

void pglr_set_picture_aspect(float aspect)
{
    g_frameAspect = aspect > 0.0f ? aspect : 0.0f;
}

void pglr_set_picture_multi(int)
{
    /* (several screens: the PC's split-screen monitors; one on the Vita) */
}

void pglr_set_menu_aspect(float aspect)
{
    g_menuAspect = aspect > 0.0f ? aspect : 0.0f;
}

void pglr_buffer_freed(uint32_t baseBlock)
{
    for (uint32_t b : g_freedBlocks)
        if (b == baseBlock)
            return;
    if (g_freedBlocks.size() < 1024)
        g_freedBlocks.push_back(baseBlock);
}

void pglr_buffer_alloc(uint32_t baseBlock)
{
    for (size_t i = 0; i < g_freedBlocks.size(); i++)
        if (g_freedBlocks[i] == baseBlock) {
            g_freedBlocks[i] = g_freedBlocks.back();
            g_freedBlocks.pop_back();
            return;
        }
}

void pglr_end_frame(void)
{
    for (uint32_t b : g_freedBlocks) {
        CmdTarget *c = (CmdTarget *)g_frame.add(CMD_TARGET, sizeof(CmdTarget));
        c->base = b;
        c->fbw = c->psm = 0;
        c->w = c->h = -1;
    }
    g_freedBlocks.clear();
    if (g_frameAspect <= 0.0f && g_menuAspect > 0.0f)
        g_frameAspect = g_menuAspect;
    std::swap(g_ready, g_frame);
    g_frame.clear();
    g_readyAspect = g_frameAspect;
    g_readyValid = true;
    g_rec = &g_frame;
    g_recStack.clear();
}

void pglr_kick(void)
{
    ensure_init();
    if (!g_readyValid)
        return;
    g_readyValid = false;
    exec_list(g_ready);
    exec_flush();
    g_shown.aspect = g_readyAspect;
    vram_end_frame(frame_number());
    vu1_end_frame();
    g_ready.clear();
}

void pglr_sync(void)
{
    /* (the kick executes the list: nothing pending) */
}

void pglr_target_stats(int *alive, unsigned *created, unsigned *reused, unsigned *retired)
{
    if (alive) *alive = 0;
    if (created) *created = 0;
    if (reused) *reused = 0;
    if (retired) *retired = 0;
}

void pglr_display(uint32_t fbBlock, uint32_t psm, uint32_t fbw, int dx, int dy, int dw, int dh)
{
    ensure_init();
    g_shown.valid = true;
    g_shown.block = fbBlock;
    g_shown.psm = psm;
    g_shown.fbw = fbw;
    g_shown.dx = dx;
    g_shown.dy = dy;
    g_shown.dw = dw;
    g_shown.dh = dh;
    if (g_displayOn)
        present(fbBlock, psm, fbw, dx, dy, dw, dh, g_shown.aspect);
}

void pglr_display_enable(int on)
{
    ensure_init();
    g_displayOn = on != 0;
    if (!g_displayOn)
        gpu::present_black();
    else if (g_shown.valid)
        present(g_shown.block, g_shown.psm, g_shown.fbw, g_shown.dx, g_shown.dy, g_shown.dw, g_shown.dh,
                g_shown.aspect);
}

void pglr_present_again(void)
{
    ensure_init();
    if (g_displayOn && g_shown.valid)
        present(g_shown.block, g_shown.psm, g_shown.fbw, g_shown.dx, g_shown.dy, g_shown.dw, g_shown.dh,
                g_shown.aspect);
}

void pglr_gpu_section(int)
{
    /* (the PC's GPU timing) */
}

/* ---- Recording ------------------------------------------------------------ */

void pglr_regs(uint64_t mask, const uint64_t *reg, const uint64_t *gen)
{
    CmdRegs *c = (CmdRegs *)g_rec->add(CMD_REGS, sizeof(CmdRegs));
    c->mask = mask;
    memcpy(c->reg, reg, sizeof(c->reg));
    memcpy(c->gen, gen, sizeof(c->gen));
}

void pglr_ad(uint32_t gsReg, uint64_t value)
{
    CmdAd *c = (CmdAd *)g_rec->add(CMD_AD, sizeof(CmdAd));
    c->addr = gsReg;
    c->value = value;
}

void pglr_target(uint32_t baseBlock, uint32_t fbw, uint32_t psm, int width, int height)
{
    CmdTarget *c = (CmdTarget *)g_rec->add(CMD_TARGET, sizeof(CmdTarget));
    c->base = baseBlock;
    c->fbw = fbw;
    c->psm = psm;
    c->w = width;
    c->h = height;
}

void pglr_target_detail(uint32_t, int, int, float, float)
{
    /* (finer targets for a buffer: the PC's road reflection resolution; the
     * Vita draws every buffer at the GS's own) */
}

void pglr_prim(uint32_t prim, const pgl::prim::GsVertex *v, int n, uint32_t flags)
{
    if (n <= 0)
        return;
    CmdPrim *c = (CmdPrim *)g_rec->add(CMD_PRIM, sizeof(CmdPrim) + sizeof(pgl::prim::GsVertex) * n);
    c->prim = prim;
    c->flags = flags;
    c->n = n;
    memcpy(c + 1, v, sizeof(pgl::prim::GsVertex) * n);
}

void pglr_gif(const void *data, uint32_t qwc, uint32_t flags)
{
    CmdGif *c = (CmdGif *)g_rec->add(CMD_GIF, sizeof(CmdGif));
    c->data = data;
    c->qwc = qwc;
    c->flags = flags;
}

void pglr_strip(const PglrVu1 *vu, uint32_t prim, const float *xyz, const float *st, const uint32_t *rgba,
                uint32_t constRgba, int n, const uint8_t *lengths, int nStrips, uint32_t flags)
{
    if (n < 3 || xyz == nullptr)
        return;
    CmdStrip *c = (CmdStrip *)g_rec->add(CMD_STRIP, sizeof(CmdStrip));
    c->vu = *vu;
    c->prim = prim;
    c->xyz = xyz;
    c->st = st;
    c->rgba = rgba;
    c->constRgba = constRgba;
    c->n = n;
    c->flags = flags;
    if (lengths != nullptr && nStrips > 0) {
        if (nStrips > 64)
            nStrips = 64;
        c->nStrips = nStrips;
        memcpy(c->lengths, lengths, (size_t)nStrips);
    } else {
        c->nStrips = 1;
        c->lengths[0] = (uint8_t)(n > 255 ? 255 : n);
    }
}

void pglr_tri16(const PglrVu1 *vu, uint32_t prim, const int16_t *xyzw, const int16_t *st, const uint32_t *rgba,
                int nTris, uint32_t flags)
{
    CmdTri16 *c = (CmdTri16 *)g_rec->add(CMD_TRI16, sizeof(CmdTri16));
    c->vu = *vu;
    c->prim = prim;
    c->xyzw = xyzw;
    c->st = st;
    c->rgba = rgba;
    c->nTris = nTris;
    c->flags = flags;
}

void pglr_model_part(const PglrVu1 *vu, const PglrModelPart *part, uint32_t flags)
{
    CmdModel *c = (CmdModel *)g_rec->add(CMD_MODEL, sizeof(CmdModel));
    c->vu = *vu;
    c->part = *part;
    c->flags = flags;
}

void pglr_model_written(const void *model)
{
    vu1_model_written(model);
}

void pglr_model_loaded(const void *model)
{
    vu1_model_written(model);
}

void pglr_modelset_loaded(const void *const *, int)
{
    /* (the PC's overlay detection: a lamp's glow drawn a hair nearer than
     * its lens - the GS draws them in order with GEQUAL, as here) */
}

void pglr_upload(uint32_t dbp, uint32_t dbw, uint32_t dpsm, int dx, int dy, int w, int h, const void *data,
                 int immediate)
{
    if (immediate) {
        ensure_init();
        vram_upload(dbp, dbw, dpsm, dx, dy, w, h, data, gstex::image_bytes(dpsm, (uint32_t)w, (uint32_t)h));
        return;
    }
    CmdUpload *c = (CmdUpload *)g_rec->add(CMD_UPLOAD, sizeof(CmdUpload));
    c->dbp = dbp;
    c->dbw = dbw;
    c->dpsm = dpsm;
    c->dx = dx;
    c->dy = dy;
    c->w = w;
    c->h = h;
    c->data = data;
}

void pglr_tex1_upload(const void *tex1Image, int immediate)
{
    if (tex1Image == nullptr)
        return;
    const uint32_t base = tex1_base(tex1Image);
    if (immediate) {
        ensure_init();
        vram_tex1_upload(tex1Image, base, nullptr);
        return;
    }
    const size_t n = tex1_copy_size(tex1Image);
    CmdTex1 *c = (CmdTex1 *)g_rec->add(CMD_TEX1_UPLOAD, sizeof(CmdTex1) + n);
    c->img = tex1Image;
    c->vramBase = base;
    c->copyBytes = (uint32_t)n;
    tex1_copy(tex1Image, c + 1);
}

void pglr_texture_source(const void *tex1Image, uint32_t vramBase, uint64_t tex0)
{
    const size_t n = tex1_copy_size(tex1Image);
    CmdTexSource *c = (CmdTexSource *)g_rec->add(CMD_TEX_SOURCE, sizeof(CmdTexSource) + n);
    c->img = tex1Image;
    c->vramBase = vramBase;
    c->tex0 = tex0;
    c->copyBytes = (uint32_t)n;
    if (tex1Image != nullptr)
        tex1_copy(tex1Image, c + 1);
}

void pglr_tex1_loaded(void *)
{
    /* (the texture cache follows the uploads' bytes: nothing to drop) */
}

void pglr_readback_flare(void)
{
    g_nextReadbackFlare = true;
}

void pglr_readback(uint32_t sbp, uint32_t sbw, uint32_t spsm, int sx, int sy, int w, int h, void *dst,
                   PglrReadbackFunc callback, uint32_t madr, uint32_t arg)
{
    CmdReadback *c = (CmdReadback *)g_rec->add(CMD_READBACK, sizeof(CmdReadback));
    c->sbp = sbp;
    c->sbw = sbw;
    c->spsm = spsm;
    c->sx = sx;
    c->sy = sy;
    c->w = w;
    c->h = h;
    c->dst = dst;
    c->cb = callback;
    c->madr = madr;
    c->arg = arg;
    c->flare = g_nextReadbackFlare ? 1u : 0u;
    g_nextReadbackFlare = false;
}

void pglr_sub_begin(const void *header)
{
    std::unique_ptr<CmdList> &l = g_subs[header];
    if (!l)
        l.reset(new CmdList());
    l->clear();
    g_recStack.push_back(g_rec);
    g_rec = l.get();
}

void pglr_sub_end(void)
{
    if (g_recStack.empty())
        return;
    g_rec = g_recStack.back();
    g_recStack.pop_back();
}

void pglr_sub_call(const void *header)
{
    CmdSubcall *c = (CmdSubcall *)g_rec->add(CMD_SUBCALL, sizeof(CmdSubcall));
    c->key = header;
}

void pglr_pfx_color_correction(uint32_t srcBlock, uint32_t dstBlock, uint32_t fbw, int w, int h,
                               const uint8_t *curve, uint32_t colR, uint32_t colG, uint32_t colB)
{
    CmdPfxColor *c = (CmdPfxColor *)g_rec->add(CMD_PFX_COLOR, sizeof(CmdPfxColor));
    c->src = srcBlock;
    c->dst = dstBlock;
    c->fbw = fbw;
    c->w = w;
    c->h = h;
    c->colR = colR;
    c->colG = colG;
    c->colB = colB;
    memcpy(c->curve, curve, sizeof(c->curve));
}

void pglr_pfx_split_rgb(uint32_t srcBlock, uint32_t blockR, uint32_t blockG, uint32_t blockB, int w, int h)
{
    CmdPfxSplit *c = (CmdPfxSplit *)g_rec->add(CMD_PFX_SPLIT, sizeof(CmdPfxSplit));
    c->src = srcBlock;
    c->r = blockR;
    c->g = blockG;
    c->b = blockB;
    c->w = w;
    c->h = h;
}

void pglr_flare_query(const PglrFlareQuery *query)
{
    PglrFlareQuery *c = (PglrFlareQuery *)g_rec->add(CMD_FLARE_QUERY, sizeof(PglrFlareQuery));
    *c = *query;
}

void pglr_set_design_scale(float kx, float ky)
{
    CmdDesign *c = (CmdDesign *)g_rec->add(CMD_DESIGN, sizeof(CmdDesign));
    c->kx = kx > 0.0f ? kx : 1.0f;
    c->ky = ky > 0.0f ? ky : 1.0f;
}

void pglr_set_line_width(float px)
{
    CmdLineWidth *c = (CmdLineWidth *)g_rec->add(CMD_LINE_WIDTH, sizeof(CmdLineWidth));
    c->px = px > 1.0f ? px : 1.0f;
}

void pglr_post_aa(uint32_t, int, int)
{
    /* (FXAA: a PC option) */
}

void pglr_half_blend(int begin, uint32_t block, uint32_t fbw, uint32_t psm, int w, int h)
{
    CmdHalfBlend *c = (CmdHalfBlend *)g_rec->add(CMD_HALF_BLEND, sizeof(CmdHalfBlend));
    c->begin = begin;
    c->base = block;
    c->fbw = fbw;
    c->psm = psm;
    c->w = w;
    c->h = h;
}

void pglr_log_once(const char *key, const char *message)
{
    gsr::log_once(key, "%s", message);
}

/* ---- Host images and GPU movies: the PC's (none on the Vita) --------------- */

uint64_t pglr_host_image_add(PglrHostImage *, uint32_t, uint32_t)
{
    return 0;                               /* ("no more images fit": the callers draw without) */
}

void pglr_host_image_lock(PglrHostImage *) {}
void pglr_host_image_unlock(PglrHostImage *) {}

float pglr_text_scale(void) { return 1.0f; }
float pglr_text_scale_x(void) { return 1.0f; }

void pglr_movie_attach(void *const *, int, int, int) {}
void pglr_movie_stamp(int, uint32_t) {}
int pglr_movie_busy(int) { return 0; }
void pglr_movie_show(int, uint32_t) {}

/* ---- Vector fonts (pgl_vfont.h): none on the Vita - the game's own glyphs -- */

void pgl_vfont_set_loaded(const char *, const void *) {}
void pgl_vfont_set_released(const void *) {}
void pgl_vfont_kanji_loaded(const char *) {}
void *pgl_vfont_face(const void *) { return nullptr; }
void pgl_vfont_palette(void *, int) {}
int pgl_vfont_glyph(void *, int, PglVGlyph *) { return 0; }
int pgl_vfont_kanji(void *, int, PglVGlyph *) { return 0; }
float pgl_vfont_kern(void *, uint32_t, uint32_t) { return 0.0f; }

float pgl_vfont_advance(const PglVGlyph *g, float xScale, float spacingX, float *shift)
{
    if (shift != nullptr)
        *shift = 0.0f;
    return g != nullptr ? g->advance * xScale + spacingX : spacingX;
}

} /* extern "C" */
