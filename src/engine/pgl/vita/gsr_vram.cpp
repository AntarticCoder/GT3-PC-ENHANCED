/* gsr_vram.cpp - the GS's local memory, the textures and the render targets
 * of the Vita renderer (gsr.h).
 *
 * The 4 MB of the GS's local memory are kept on the CPU as the GS lays
 * them out (gs_tex_space.h): the uploads, the Tex1 sets and the CLUT loads
 * read and write it there, and a texture is decoded from it (gs_tex_decode.h)
 * into a GPU texture, kept while the pages it reads are not written again
 * (a write serial per 8 KB page).  The buffers the GS draws into are GPU
 * targets (gsr_gpu.h) at the GS's resolution, found by their base block; a
 * texture whose base is a target's - a picture drawn and sampled again: the
 * reflections, the blurs, the menus' backgrounds - samples the target
 * itself.  Where the CPU must see what was drawn (a readback, the plane
 * split) the target is read back. */
#include "engine/pgl/vita/gsr.h"

#include "engine/pgl/native/gs_tex1.h"
#include "engine/pgl/native/gs_tex_decode.h"
#include "engine/pgl/native/gs_tex_format.h"
#include "engine/pgl/native/gs_tex_space.h"
#include "platform/log.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace gsr {
namespace {

using namespace gstex;

constexpr uint32_t kPages = GS_MEM_BLOCKS / GS_PAGE_BLOCKS;     /* 512 */
constexpr int kMaxTargetW = 2048, kMaxTargetH = 1024;
constexpr uint64_t kTextureFrames = 600;    /* a texture unused this long is dropped */

TexSpace g_mem;
uint32_t g_pageSerial[kPages];
uint32_t g_serial = 1;

ClutBuffer g_clut;
uint64_t g_clutHash = 0;

std::map<uint32_t, std::unique_ptr<Target>> g_targets;
struct Size {
    int w = 0, h = 0;
};
std::unordered_map<uint32_t, Size> g_sizes;

/* A decoded texture. */
struct Tex {
    gpu::Texture *gpu = nullptr;
    uint32_t serial = 0;            /* g_serial when decoded */
    BlockRange pages;               /* the pages it read (for the serials) */
    Rect rect;
    uint64_t lastFrame = 0;
};
std::unordered_map<uint64_t, Tex> g_texs;

/* A VRAM-less Tex1 set (pglr_texture_source): its own laid-out space. */
struct Source {
    bool active = false;
    uint64_t tex0 = 0;              /* (CLD cleared) */
    uint32_t cbp = 0;
    TexSpace *space = nullptr;
    uint64_t id = 0;
};
Source g_src;
struct SourceSpace {
    TexSpace space;
    uint64_t id = 0;
    uint64_t lastFrame = 0;
};
std::unordered_map<uint64_t, SourceSpace> g_sourceSpaces;
uint64_t g_frameNow = 0;

inline uint64_t mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xFF51AFD7ED558CCDull;
}

void bump_pages(const BlockRange &r)
{
    const uint32_t s = ++g_serial;
    if (r.empty() || r.count() >= GS_MEM_BLOCKS) {
        for (uint32_t p = 0; p < kPages; p++)
            g_pageSerial[p] = s;
        return;
    }
    for (uint32_t b = r.first; b <= r.last; b += GS_PAGE_BLOCKS)
        g_pageSerial[(b / GS_PAGE_BLOCKS) % kPages] = s;
    g_pageSerial[(r.last / GS_PAGE_BLOCKS) % kPages] = s;
}

uint32_t pages_serial(const BlockRange &r)
{
    if (r.empty())
        return 0;
    uint32_t s = 0;
    const uint32_t p0 = r.first / GS_PAGE_BLOCKS, p1 = r.last / GS_PAGE_BLOCKS;
    for (uint32_t p = p0; p <= p1 && p - p0 < kPages; p++)
        s = std::max(s, g_pageSerial[p % kPages]);
    return s;
}

bool psm_direct_colour(uint32_t psm)
{
    return psm == PSMCT32 || psm == PSMCT24 || psm == PSMCT16 || psm == PSMCT16S;
}

/* RGBA8 of a raw pixel of a direct format (a target's view of an upload). */
uint32_t to_rgba(uint32_t psm, uint32_t raw)
{
    if (psm == PSMCT32)
        return raw;
    if (psm == PSMCT24)
        return raw & 0x00FFFFFFu;
    /* CT16: 5:5:5:1, the alpha bit as 0x80 */
    const uint32_t r = (raw & 0x1F) << 3, g = ((raw >> 5) & 0x1F) << 3, b = ((raw >> 10) & 0x1F) << 3;
    return r | g << 8 | b << 16 | ((raw & 0x8000) ? 0x80000000u : 0u);
}

/* The target holding texel (0, 0) of the buffer (tbp, tbw): at its base,
 * or a whole number of pages into it with its width (the lower half of a
 * buffer, a second picture beside the first); (ox, oy) the texel's pixel. */
Target *target_holding(uint32_t tbp, uint32_t tbw, int *ox, int *oy)
{
    auto it = g_targets.upper_bound(tbp);
    if (it == g_targets.begin())
        return nullptr;
    --it;
    Target *t = it->second.get();
    if (!t->written)
        return nullptr;
    const uint32_t d = tbp - t->base;
    if (d == 0) {
        *ox = *oy = 0;
        return t;
    }
    if (d % GS_PAGE_BLOCKS != 0 || tbw != t->fbw || t->fbw == 0)
        return nullptr;
    const uint32_t pages = d / GS_PAGE_BLOCKS;
    *ox = (int)(pages % t->fbw) * 64;
    *oy = (int)(pages / t->fbw) * 32;
    if (*ox >= t->w || *oy >= t->h)
        return nullptr;
    return t;
}

/* A target's first picture: what the GS memory holds there (an image
 * uploaded into a buffer before it is drawn into). */
void target_fill_from_vram(Target &t)
{
    const BlockRange r = image_blocks(t.psm, t.base, std::max(1u, t.fbw), 0, 0, (uint32_t)t.w, (uint32_t)t.h);
    bool any = false;
    for (uint32_t b = r.first; !r.empty() && b <= r.last && !any; b++)
        any = g_mem.written(b & (GS_MEM_BLOCKS - 1));
    if (!any || !psm_direct_colour(t.psm))
        return;
    std::vector<uint32_t> px((size_t)t.w * t.h);
    for (int y = 0; y < t.h; y++)
        for (int x = 0; x < t.w; x++)
            px[(size_t)y * t.w + x] = to_rgba(t.psm, g_mem.read(t.psm, t.base, std::max(1u, t.fbw), x, y));
    gpu::target_write(t.gpu, 0, 0, t.w, t.h, px.data());
    t.written = true;
}

/* The set a Tex1 copy describes, its uploads moved to vramBase. */
bool tex1_set_of(const void *img, uint32_t vramBase, const void *copy, Tex1Set &set)
{
    bool ok;
    if (copy != nullptr) {
        const uint8_t *hdr = static_cast<const uint8_t *>(copy);
        uint32_t texPtr, xferPtr;
        uint16_t nTex, nXfer;
        memcpy(&texPtr, hdr + 0x18, 4);
        memcpy(&xferPtr, hdr + 0x1C, 4);
        memcpy(&nTex, hdr + 0x14, 2);
        memcpy(&nXfer, hdr + 0x16, 2);
        const uint8_t *tex = hdr + 0x30;
        const uint8_t *xfer = tex + (texPtr != 0 ? (size_t)nTex * 0x28 : 0);
        ok = tex1_from_copy(hdr, texPtr != 0 ? tex : nullptr, xferPtr != 0 ? xfer : nullptr, set);
    } else {
        ok = tex1_from_memory(img, set);
    }
    if (!ok)
        return false;
    const uint32_t delta = (vramBase - set.vramBase) & (GS_MEM_BLOCKS - 1);
    if (delta != 0) {
        for (Tex1Upload &u : set.uploads)
            u.t.dbp = (u.t.dbp + delta) & (GS_MEM_BLOCKS - 1);
        set.vramBase = vramBase & (GS_MEM_BLOCKS - 1);
    }
    return true;
}

void drop_texture(Tex &t)
{
    gpu::texture_destroy(t.gpu);
    t.gpu = nullptr;
}

} // namespace

/* ======================================================================== */

void vram_init()
{
    g_mem.reset(0, GS_MEM_BLOCKS);
    for (uint32_t p = 0; p < kPages; p++)
        g_pageSerial[p] = 1;
}

void vram_upload(uint32_t dbp, uint32_t dbw, uint32_t dpsm, int dx, int dy, int w, int h, const void *data,
                 size_t bytes)
{
    if (data == nullptr || w <= 0 || h <= 0)
        return;
    Transfer t;
    t.dbp = dbp & (GS_MEM_BLOCKS - 1);
    t.dbw = dbw;
    t.dpsm = dpsm;
    t.dsax = (uint32_t)dx;
    t.dsay = (uint32_t)dy;
    t.w = (uint32_t)w;
    t.h = (uint32_t)h;
    g_mem.upload(t, data, bytes);
    bump_pages(image_blocks(dpsm, t.dbp, std::max(1u, dbw), t.dsax, t.dsay, t.w, t.h));
    /* into a buffer that is a drawn target: its picture too */
    auto it = g_targets.find(t.dbp);
    if (it != g_targets.end() && it->second->written && psm_direct_colour(dpsm) && dbw == it->second->fbw) {
        Target &tg = *it->second;
        const int x0 = std::max(0, dx), y0 = std::max(0, dy);
        const int x1 = std::min(tg.w, dx + w), y1 = std::min(tg.h, dy + h);
        if (x1 > x0 && y1 > y0) {
            std::vector<uint32_t> px((size_t)(x1 - x0) * (y1 - y0));
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                    px[(size_t)(y - y0) * (x1 - x0) + (x - x0)] = to_rgba(dpsm, g_mem.read(dpsm, t.dbp, dbw, x, y));
            gpu::target_write(tg.gpu, x0, y0, x1 - x0, y1 - y0, px.data());
        }
    }
}

void vram_tex1_upload(const void *img, uint32_t vramBase, const void *copy)
{
    Tex1Set set;
    if (img == nullptr || !tex1_set_of(img, vramBase, copy, set))
        return;
    for (const Tex1Upload &u : set.uploads)
        if (u.data != nullptr)
            vram_upload(u.t.dbp, u.t.dbw, u.t.dpsm, 0, 0, (int)u.t.w, (int)u.t.h, u.data, u.bytes);
}

void vram_texture_source(const void *img, uint32_t vramBase, uint64_t tex0, const void *copy)
{
    g_src = Source();
    if (img == nullptr)
        return;
    Tex1Set set;
    if (!tex1_set_of(img, vramBase, copy, set))
        return;
    /* the set laid out once per place and contents (its uploads' pixels and
     * sizes): a frame draws it again and again */
    uint64_t id = mix((uint64_t)(uintptr_t)img, vramBase);
    for (const Tex1Upload &u : set.uploads)
        id = mix(mix(id, (uint64_t)(uintptr_t)u.data), (uint64_t)u.t.dbp << 32 | u.bytes);
    SourceSpace &s = g_sourceSpaces[id];
    if (s.id != id) {
        tex1_layout(set, s.space);
        s.id = id;
    }
    s.lastFrame = g_frameNow;
    g_src.active = true;
    g_src.tex0 = tex0 & ~(7ull << 61);
    g_src.cbp = (uint32_t)(tex0 >> 37) & 0x3FFF;
    g_src.space = &s.space;
    g_src.id = id;
}

void vram_clut_load(uint64_t tex0, uint64_t texclut)
{
    const Tex0 t = Tex0::decode(tex0);
    const TexClut tc = TexClut::decode(texclut);
    const TexSpace &space = (g_src.active && g_src.space->contains(t.cbp)) ? *g_src.space : g_mem;
    g_clut.load(space, t, &tc);
    uint64_t h = mix(0x1234, g_clut.cpsm());
    for (uint32_t i = 0; i < 256; i++)
        h = mix(h, g_clut.lookup_raw(PSMT8, 0, i));
    for (uint32_t csa = 16; csa < 32; csa++)
        for (uint32_t i = 0; i < 16; i++)
            h = mix(h, g_clut.lookup_raw(PSMT4, csa, i));
    g_clutHash = h;
}

bool vram_texture(uint64_t tex0, uint64_t tex1, uint64_t clamp, uint64_t texa, Target *into, gpu::Sampler &out)
{
    const Tex0 t = Tex0::decode(tex0);
    const Tex1 t1 = Tex1::decode(tex1);
    const Clamp c = Clamp::decode(clamp);
    const Texa ta = Texa::decode(texa);
    out = gpu::Sampler();
    out.linear = t1.mmag != 0;
    const bool source = g_src.active && (tex0 & ~(7ull << 61)) == g_src.tex0;

    /* a drawn buffer: the target itself */
    int ox = 0, oy = 0;
    Target *tt = source ? nullptr : target_holding(t.tbp0, t.tbw, &ox, &oy);
    if (tt != nullptr && psm_direct_colour(t.psm)) {
        if (t.psm != tt->psm)
            log_once("gsr-tex-psm", "gsr: a target sampled in another format (%s as %s): read as it is",
                     psm_name(tt->psm), psm_name(t.psm));
        out.tex = tt == into ? gpu::copy_of(tt->gpu) : gpu::target_texture(tt->gpu);
        out.x0 = (float)-ox;
        out.y0 = (float)-oy;
        out.w = (float)tt->w;
        out.h = (float)tt->h;
        out.repeatU = c.wms == 0;
        out.repeatV = c.wmt == 0;
        tt->lastFrame = g_frameNow;
        return true;
    }
    if (tt != nullptr)
        log_once("gsr-tex-indexed-target", "gsr: a target sampled as an indexed texture: read from memory");

    /* decoded from memory (or from the set's own space) */
    if (!psm_valid(t.psm) || t.tw > 10 || t.th > 10)
        return false;
    const Rect r = decode_region(t, c);
    if (r.w == 0 || r.h == 0)
        return false;
    const bool indexed = psm_indexed(t.psm);
    uint64_t key = mix(tex0 & ((1ull << 34) - 1), (uint64_t)r.x | (uint64_t)r.y << 16 | (uint64_t)r.w << 32 |
                                                     (uint64_t)r.h << 48);
    const bool usesTexa = t.psm == PSMCT24 || t.psm == PSMCT16 || t.psm == PSMCT16S ||
                          (indexed && t.cpsm != PSMCT32);
    if (usesTexa)
        key = mix(key, texa);
    if (indexed)
        key = mix(mix(key, g_clutHash), t.csa);
    if (source)
        key = mix(key, g_src.id);
    Tex &e = g_texs[key];
    const BlockRange pages = source ? BlockRange() : texture_blocks(t);
    const uint32_t now = source ? 0 : pages_serial(pages);
    if (e.gpu == nullptr || now > e.serial) {
        std::vector<uint32_t> px((size_t)r.w * r.h);
        decode_tex0(source ? *g_src.space : g_mem, t, indexed ? &g_clut : nullptr, ta, r.x, r.y, r.w, r.h,
                    px.data(), r.w);
        if (e.gpu != nullptr && gpu::texture_width(e.gpu) == (int)r.w && gpu::texture_height(e.gpu) == (int)r.h) {
            gpu::texture_update(e.gpu, 0, 0, (int)r.w, (int)r.h, px.data());
        } else {
            drop_texture(e);
            e.gpu = gpu::texture_create((int)r.w, (int)r.h, px.data());
        }
        e.serial = g_serial;
        e.pages = pages;
        e.rect = r;
    }
    e.lastFrame = g_frameNow;
    out.tex = e.gpu;
    out.x0 = (float)r.x;
    out.y0 = (float)r.y;
    out.w = (float)r.w;
    out.h = (float)r.h;
    /* REPEAT over the whole texture; the region forms as clamps */
    out.repeatU = c.wms == 0 && r.w == t.width();
    out.repeatV = c.wmt == 0 && r.h == t.height();
    return true;
}

/* ---- Targets -------------------------------------------------------------------- */

Target *target_for(uint32_t base, uint32_t fbw, uint32_t psm, int minW, int minH)
{
    base &= GS_MEM_BLOCKS - 1;
    const Size known = g_sizes.count(base) ? g_sizes[base] : Size();
    int w = std::max({minW, known.w, 1});
    int h = std::max({minH, known.h, 1});
    w = std::min(w, kMaxTargetW);
    h = std::min(h, kMaxTargetH);
    std::unique_ptr<Target> &slot = g_targets[base];
    if (slot && slot->w >= w && slot->h >= h) {
        slot->fbw = fbw != 0 ? fbw : slot->fbw;
        slot->lastFrame = g_frameNow;
        return slot.get();
    }
    std::unique_ptr<Target> t(new Target);
    t->base = base;
    t->fbw = fbw;
    t->psm = psm;
    t->w = slot ? std::max(slot->w, w) : w;
    t->h = slot ? std::max(slot->h, h) : h;
    t->gpu = gpu::target_create(t->w, t->h);
    t->lastFrame = g_frameNow;
    if (slot) {
        /* grown: the picture kept */
        gpu::target_copy(slot->gpu, 0, 0, slot->w, slot->h, t->gpu, 0, 0, slot->w, slot->h);
        t->written = slot->written;
        gpu::target_destroy(slot->gpu);
    } else {
        target_fill_from_vram(*t);
    }
    slot = std::move(t);
    return slot.get();
}

Target *target_find(uint32_t base)
{
    auto it = g_targets.find(base & (GS_MEM_BLOCKS - 1));
    return it != g_targets.end() ? it->second.get() : nullptr;
}

void target_size(uint32_t base, uint32_t fbw, uint32_t psm, int w, int h)
{
    base &= GS_MEM_BLOCKS - 1;
    if (w < 0) {
        /* (freed: its picture goes; a buffer made there again starts anew) */
        auto it = g_targets.find(base);
        if (it != g_targets.end()) {
            gpu::target_destroy(it->second->gpu);
            g_targets.erase(it);
        }
        g_sizes.erase(base);
        return;
    }
    (void)fbw;
    (void)psm;
    Size &s = g_sizes[base];
    s.w = w;
    s.h = h;
}

/* ---- Readbacks ------------------------------------------------------------------ */

void vram_readback(const CmdReadback &r)
{
    if (r.dst == nullptr || r.w <= 0 || r.h <= 0) {
        if (r.cb != nullptr)
            r.cb(r.madr, r.arg);
        return;
    }
    const size_t n = (size_t)r.w * r.h;
    std::vector<uint32_t> px(n);
    Target *t = target_find(r.sbp);
    if (t != nullptr && t->written && r.sx + r.w <= t->w && r.sy + r.h <= t->h) {
        gpu::target_read(t->gpu, r.sx, r.sy, r.w, r.h, px.data());
    } else {
        for (int y = 0; y < r.h; y++)
            for (int x = 0; x < r.w; x++)
                px[(size_t)y * r.w + x] = to_rgba(r.spsm == PSMCT32 || r.spsm == PSMCT24 ? r.spsm : PSMCT16,
                                                  g_mem.read(r.spsm, r.sbp, std::max(1u, r.sbw), r.sx + x, r.sy + y));
    }
    uint8_t *o = static_cast<uint8_t *>(r.dst);
    for (size_t i = 0; i < n; i++) {
        const uint32_t c = px[i];
        switch (r.spsm) {
        case PSMCT32:
            memcpy(o + 4 * i, &c, 4);
            break;
        case PSMCT24:
            o[3 * i] = (uint8_t)c;
            o[3 * i + 1] = (uint8_t)(c >> 8);
            o[3 * i + 2] = (uint8_t)(c >> 16);
            break;
        default: {
            const uint16_t v = (uint16_t)(((c >> 3) & 0x1F) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10) |
                                          ((c & 0x80000000u) ? 0x8000 : 0));
            memcpy(o + 2 * i, &v, 2);
            break;
        }
        }
    }
    if (r.cb != nullptr)
        r.cb(r.madr, r.arg);
}

void vram_split_planes(const CmdPfxSplit &c)
{
    Target *src = target_find(c.src);
    if (src == nullptr || c.w <= 0 || c.h <= 0)
        return;
    const int w = std::min(c.w, src->w), h = std::min(c.h, src->h);
    std::vector<uint32_t> px((size_t)w * h);
    gpu::target_read(src->gpu, 0, 0, w, h, px.data());
    const uint32_t bw = (uint32_t)(w + 63) / 64;
    const uint32_t blocks[3] = {c.r, c.g, c.b};
    for (int k = 0; k < 3; k++) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                g_mem.write(PSMT8H, blocks[k], bw, (uint32_t)x, (uint32_t)y, (px[(size_t)y * w + x] >> (8 * k)) & 0xFF);
        bump_pages(image_blocks(PSMCT32, blocks[k], bw, 0, 0, (uint32_t)w, (uint32_t)h));
        /* (the planes are memory's now, not a drawn picture's) */
        if (Target *pt = target_find(blocks[k]))
            pt->written = false;
    }
}

uint32_t vram_read32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    return g_mem.read(PSMCT32, bp, bw, x, y);
}

void vram_end_frame(uint64_t frame)
{
    g_frameNow = frame;
    for (auto it = g_texs.begin(); it != g_texs.end();) {
        if (frame - it->second.lastFrame > kTextureFrames) {
            drop_texture(it->second);
            it = g_texs.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = g_sourceSpaces.begin(); it != g_sourceSpaces.end();) {
        if (frame - it->second.lastFrame > kTextureFrames && (!g_src.active || g_src.id != it->first))
            it = g_sourceSpaces.erase(it);
        else
            ++it;
    }
}

} /* namespace gsr */
