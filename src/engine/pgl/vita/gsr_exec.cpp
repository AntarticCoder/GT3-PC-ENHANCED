/* gsr_exec.cpp - the GS of the Vita renderer (gsr.h).
 *
 * The register-level GS of the PC renderer's executor (src/engine/pgl/
 * native/pgl_exec.cpp: write_reg, the PACKED / REGLIST / IMAGE decoder,
 * the vertex queue), drawing through gsr_gpu.h.  A primitive's vertices
 * become GS window vertices (gpu::Vertex) under the draw state taken from
 * the registers when the state last changed (pgl::gs::translate); the
 * vertices of one state are drawn together when it changes.
 *
 * What the GPU (OpenGL ES 2) lacks is done here:
 *   - the blend's C (As / 128, FIX / 128) cannot leave in a second output
 *     (dual-source blending): a draw whose blend uses it is drawn with C in
 *     the alpha output (SRC_ALPHA) and its colour channels only, then - if
 *     the frame's alpha is written - once more for the alpha alone (the
 *     GS writes As, never blended), with the depth test EQUAL where the
 *     first wrote depth (the same fragments, the last one's alpha kept);
 *   - flat shading (PRIM IIP 0): the kicking vertex's colour on all three;
 *   - lines and points: quads one pixel across. */
#include "engine/pgl/vita/gsr.h"

#include "engine/pgl/native/gs_tex_format.h"
#include "platform/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gsr {
namespace {

namespace gs = pgl::gs;
namespace pr = pgl::prim;

/* GS register addresses */
enum : uint32_t {
    A_PRIM = 0x00, A_RGBAQ = 0x01, A_ST = 0x02, A_UV = 0x03, A_XYZF2 = 0x04, A_XYZ2 = 0x05,
    A_FOG = 0x0A, A_XYZF3 = 0x0C, A_XYZ3 = 0x0D, A_PRMODE = 0x1B,
    A_BITBLTBUF = 0x50, A_TRXPOS = 0x51, A_TRXREG = 0x52, A_TRXDIR = 0x53
};

/* the shadows' addresses (pgl_exec.cpp kCtxAddr / kGenAddr; context 2 +1) */
const uint8_t kCtxAddr[gs::REG_COUNT] = {0x4C, 0x18, 0x4A, 0x4E, 0x40, 0x42, 0x47, 0x08, 0x16, 0x14, 0x06,
                                         0x34, 0x36};
const uint8_t kGenAddr[gs::GEN_COUNT] = {0x46, 0x44, 0x45, 0x3D, 0x49, 0x1A, 0x22, 0x3B, 0x1C, 0x3F};
int8_t g_addrReg[0x80], g_addrCtx[0x80], g_addrGen[0x80];

/* A vertex as the GS registers held it at its XYZ write. */
struct Vtx {
    uint16_t x = 0, y = 0;
    uint32_t z = 0;
    uint8_t f = 0;
    uint32_t rgba = 0;
    float s = 0, t = 0, q = 1;
    uint16_t u = 0, v = 0;
};

struct Gs {
    uint64_t ctx[2][gs::REG_COUNT] = {};
    uint64_t gen[gs::GEN_COUNT] = {};
    uint32_t prim = 0;
    bool fullColor = false;
    uint64_t prmode = 0;
    uint32_t rgba = 0x80808080u;
    float s = 0, t = 0, q = 1;
    uint16_t u = 0, v = 0;
    uint8_t fog = 0;
    Vtx queue[2];
    Vtx fan0;
    int count = 0;
    uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0;
    /* the CLUT buffer's CBP0 / CBP1 (TEX0 CLD 2..5) */
    uint32_t cbp0 = ~0u, cbp1 = ~0u;
} g;

/* The draw state the vertices are batched under. */
struct Batch {
    bool valid = false;
    bool skip = true;
    gs::DrawState ds;
    Target *rt = nullptr;
    bool tme = false, fst = false, iip = true;
    float texW = 1, texH = 1;
    gpu::Sampler samp;
    float ofx = 0, ofy = 0;
    uint8_t zpsm = 0;
    uint64_t tex0 = 0;
    std::vector<gpu::Vertex> verts;
} g_b;
bool g_dirty = true;

Vu1View g_vu1View;
float g_lineWidth = 1.0f;

/* an image transfer in a GIF block (BITBLTBUF / TRXPOS / TRXREG / TRXDIR,
 * IMAGE data) */
struct Xfer {
    bool active = false;
    uint32_t dbp = 0, dbw = 0, dpsm = 0;
    int dx = 0, dy = 0, w = 0, h = 0;
    size_t bytes = 0;
    std::vector<uint8_t> data;
} g_xfer;

/* the half-strength draws' picture at their begin (pglr_half_blend) */
gpu::Target *g_halfSnap = nullptr;
Target *g_halfTarget = nullptr;

uint64_t g_frame = 0;

/* ---- Draw state -------------------------------------------------------------- */

void flush();

/* The state of the primitives that follow, taken again from the registers
 * when they changed (g_dirty). */
void ensure_state()
{
    if (g_b.valid && !g_dirty)
        return;
    flush();
    g_dirty = false;
    Batch &b = g_b;
    b.valid = true;
    b.skip = true;
    b.rt = nullptr;
    const int c = (g.prim & pr::PRIM_CTXT) ? 1 : 0;
    gs::Regs r;
    memcpy(r.reg, g.ctx[c], sizeof(r.reg));
    memcpy(r.gen, g.gen, sizeof(r.gen));
    /* PRMODECONT.AC 0: the attributes are PRMODE's (the type stays PRIM's) */
    uint32_t prim = g.prim;
    if ((g.gen[gs::GEN_PRMODECONT] & 1) == 0)
        prim = (prim & 7) | ((uint32_t)g.prmode & 0x7F8);
    b.ds = gs::translate(r, prim);
    const gs::Prim p = gs::decodePrim(prim);
    b.tme = p.tme;
    b.fst = p.fst;
    b.iip = p.iip;
    const gs::Frame fr = gs::decodeFrame(g.ctx[c][gs::REG_FRAME]);
    const gs::XyOffset off = gs::decodeXyOffset(g.ctx[c][gs::REG_XYOFFSET]);
    b.ofx = (float)off.ofx * 0.0625f;
    b.ofy = (float)off.ofy * 0.0625f;
    b.zpsm = b.ds.zpsm;
    if (b.ds.passCount == 0)
        return;
    const uint32_t base = (uint32_t)fr.fbp * 32u;
    const gs::Zbuf zb = gs::decodeZbuf(g.ctx[c][gs::REG_ZBUF]);
    if (base == (uint32_t)zb.zbp * 32u && (b.ds.depthTest || b.ds.depthWrite)) {
        log_once("gsr-depth-frame", "gsr: a draw into its own Z buffer: not drawn");
        return;
    }
    const int fbwPx = std::max(1, (int)fr.fbw) * 64;
    b.rt = target_for(base, fr.fbw, fr.psm, std::min(fbwPx, (int)b.ds.scissor.x1 + 1), (int)b.ds.scissor.y1 + 1);
    if (b.rt == nullptr)
        return;
    bool depth = b.ds.depthTest || b.ds.depthWrite;
    for (int i = 0; i < b.ds.passCount && i < 2; i++)
        depth = depth || b.ds.pass[i].depthWrite;
    if (depth)
        gpu::target_attach_depth(b.rt->gpu);
    b.texW = b.texH = 1.0f;
    b.tex0 = g.ctx[c][gs::REG_TEX0];
    if (b.tme) {
        const gstex::Tex0 t = gstex::Tex0::decode(b.tex0);
        b.texW = (float)t.width();
        b.texH = (float)t.height();
        if (!vram_texture(b.tex0, g.ctx[c][gs::REG_TEX1], g.ctx[c][gs::REG_CLAMP], g.gen[gs::GEN_TEXA], b.rt,
                          b.samp))
            return;
    }
    b.skip = false;
}

/* ---- The passes ---------------------------------------------------------------- */

gpu::DrawParams base_params(const Batch &b)
{
    const gs::DrawState &ds = b.ds;
    gpu::DrawParams p;
    p.tme = b.tme;
    if (b.tme) {
        const gstex::Tex0 t = gstex::Tex0::decode(b.tex0);
        p.tfx = (uint8_t)t.tfx;
        p.tcc = t.tcc != 0;
        p.fullColor = g.fullColor;
    }
    p.fog = ds.fog;
    p.fogR = ds.fogColor.r;
    p.fogG = ds.fogColor.g;
    p.fogB = ds.fogColor.b;
    p.alphaFunc = ds.alphaFunc;
    p.aref = ds.aref;
    p.fba = ds.fba;
    p.date = ds.date;
    p.datm = ds.datm;
    p.scanmask = ds.scanmask;
    p.depthTest = ds.depthTest;
    p.depthFunc = ds.depthFunc;
    p.sx0 = ds.scissor.x0;
    p.sy0 = ds.scissor.y0;
    p.sx1 = ds.scissor.x1;
    p.sy1 = ds.scissor.y1;
    p.premul = ds.blend.premul;
    p.cFix = ds.blend.c == gs::CSource::Fix;
    p.fix = ds.blend.fix;
    return p;
}

bool uses_c(gs::BlendFactor f)
{
    return f == gs::BlendFactor::SrcC || f == gs::BlendFactor::InvSrcC;
}

/* The batch drawn: each pass of the alpha test (DrawState::pass), split
 * as the GPU needs it (the file comment). */
void draw_passes(Batch &b)
{
    const gs::DrawState &ds = b.ds;
    const gs::Blend &bl = ds.blend;
    const gpu::Vertex *v = b.verts.data();
    const int n = (int)b.verts.size();
    for (int i = 0; i < ds.passCount && i < 2; i++) {
        const gs::Pass &pass = ds.pass[i];
        const uint8_t mask = pass.writeMask & ds.frameWriteMask;
        if (mask == 0 && !pass.depthWrite)
            continue;
        gpu::DrawParams p = base_params(b);
        p.gate = pass.gate;
        p.depthWrite = pass.depthWrite;
        p.writeMask = mask;
        if (!bl.enable) {
            gpu::draw(b.rt->gpu, p, b.samp, v, n);
            continue;
        }
        if (bl.ad == gs::AdMode::Shader) {
            /* C = Ad with no fixed-function form: the shader from a copy of
             * the target */
            p.blendAd = true;
            p.adSel = bl.adSel;
            gpu::draw(b.rt->gpu, p, b.samp, v, n);
            continue;
        }
        p.blend = true;
        p.src = bl.src;
        p.dst = bl.dst;
        p.op = bl.op;
        if (bl.ad == gs::AdMode::TwoPass && (mask & gs::WRITE_RGB) != 0) {
            /* C = Ad as two DEST_ALPHA passes (Ad / 255 each): the first
             * without the alpha or depth writes and with the form's dst, the
             * second with dst ONE and the pass's writes (pgl_exec.cpp
             * pass_blend) */
            gpu::DrawParams a = p;
            a.writeMask = mask & gs::WRITE_RGB;
            a.depthWrite = false;
            gpu::draw(b.rt->gpu, a, b.samp, v, n);
            p.dst = gs::BlendFactor::One;
            gpu::draw(b.rt->gpu, p, b.samp, v, n);
            continue;
        }
        if (!uses_c(bl.src) && !uses_c(bl.dst)) {
            gpu::draw(b.rt->gpu, p, b.samp, v, n);
            continue;
        }
        /* C in the alpha output: the colour pass, then the alpha's own */
        gpu::DrawParams cp = p;
        cp.alphaIsC = true;
        cp.writeMask = mask & gs::WRITE_RGB;
        if (cp.writeMask != 0 || cp.depthWrite)
            gpu::draw(b.rt->gpu, cp, b.samp, v, n);
        if (mask & gs::WRITE_A) {
            gpu::DrawParams ap = base_params(b);
            ap.gate = pass.gate;
            ap.writeMask = gs::WRITE_A;
            ap.depthWrite = false;
            if (cp.depthWrite && ap.depthTest)
                ap.depthFunc = gs::Compare::Equal;
            gpu::draw(b.rt->gpu, ap, b.samp, v, n);
        }
    }
    if (b.rt != nullptr)
        b.rt->written = true;
}

void flush()
{
    if (g_b.verts.empty())
        return;
    if (g_b.valid && !g_b.skip && g_b.rt != nullptr)
        draw_passes(g_b);
    g_b.verts.clear();
}

/* ---- Primitives ---------------------------------------------------------------- */

gpu::Vertex convert(const Vtx &v)
{
    const Batch &b = g_b;
    gpu::Vertex o;
    o.x = (float)v.x * 0.0625f - b.ofx;
    o.y = (float)v.y * 0.0625f - b.ofy;
    o.z = pr::depthOf(v.z, b.zpsm);
    if (!b.tme) {
        o.s = o.t = 0;
        o.q = 1;
    } else if (b.fst) {
        o.s = (float)v.u * 0.0625f;
        o.t = (float)v.v * 0.0625f;
        o.q = 1;
    } else {
        o.s = v.s * b.texW;
        o.t = v.t * b.texH;
        o.q = v.q;
    }
    o.rgba = v.rgba;
    o.fog = (float)v.f;
    return o;
}

/* A quad of the corners a, b, c, d (a strip's order) as two triangles. */
void push_quad(const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c, const gpu::Vertex &d)
{
    std::vector<gpu::Vertex> &o = g_b.verts;
    o.push_back(a);
    o.push_back(b);
    o.push_back(c);
    o.push_back(b);
    o.push_back(d);
    o.push_back(c);
}

void emit_point(const Vtx &k)
{
    ensure_state();
    if (g_b.skip)
        return;
    const gpu::Vertex c = convert(k);
    gpu::Vertex q[4] = {c, c, c, c};
    /* the pixel the GS's point covers: its sample (x, y) rounded */
    const float x = std::floor(c.x + 0.5f), y = std::floor(c.y + 0.5f);
    q[0].x = q[2].x = x - 0.5f;
    q[1].x = q[3].x = x + 0.5f;
    q[0].y = q[1].y = y - 0.5f;
    q[2].y = q[3].y = y + 0.5f;
    push_quad(q[0], q[1], q[2], q[3]);
}

void emit_line(const Vtx &a, const Vtx &k)
{
    ensure_state();
    if (g_b.skip)
        return;
    gpu::Vertex A = convert(a), B = convert(k);
    if (!g_b.iip)
        A.rgba = B.rgba;
    float dx = B.x - A.x, dy = B.y - A.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1e-4f) {
        dx /= len;
        dy /= len;
    } else {
        dx = 1.0f;
        dy = 0.0f;
    }
    const float h = std::max(g_lineWidth, 1.0f) * 0.5f;
    const float nx = -dy * h, ny = dx * h;
    gpu::Vertex c[4] = {A, A, B, B};
    c[0].x = A.x + nx; c[0].y = A.y + ny;
    c[1].x = A.x - nx; c[1].y = A.y - ny;
    c[2].x = B.x + nx; c[2].y = B.y + ny;
    c[3].x = B.x - nx; c[3].y = B.y - ny;
    push_quad(c[0], c[1], c[2], c[3]);
}

void emit_tri(const Vtx &k, const Vtx &a, const Vtx &b)
{
    ensure_state();
    if (g_b.skip)
        return;
    gpu::Vertex K = convert(k), A = convert(a), B = convert(b);
    if (!g_b.iip)
        A.rgba = B.rgba = K.rgba;
    g_b.verts.push_back(K);
    g_b.verts.push_back(A);
    g_b.verts.push_back(B);
}

void emit_sprite(const Vtx &a, const Vtx &k)
{
    ensure_state();
    if (g_b.skip)
        return;
    gpu::Vertex A = convert(a), B = convert(k);
    if (g_b.tme && !g_b.fst) {
        /* STQ sprites: S / Q per corner */
        const float qa = A.q != 0 ? A.q : 1, qb = B.q != 0 ? B.q : 1;
        A.s /= qa;
        A.t /= qa;
        B.s /= qb;
        B.t /= qb;
        A.q = B.q = 1;
    }
    /* the kicking vertex's colour, Z and fog over the sprite */
    gpu::Vertex c[4];
    for (int i = 0; i < 4; i++) {
        c[i] = B;
        c[i].x = (i & 1) ? B.x : A.x;
        c[i].s = (i & 1) ? B.s : A.s;
        c[i].y = (i & 2) ? B.y : A.y;
        c[i].t = (i & 2) ? B.t : A.t;
    }
    push_quad(c[0], c[1], c[2], c[3]);
}

/* The GS vertex queue: a vertex arrives (kick: XYZ2 / XYZF2). */
void vertex(const Vtx &v, bool kick)
{
    switch (g.prim & 7) {
    case 0:
        if (kick)
            emit_point(v);
        break;
    case 1:
        g.queue[g.count++] = v;
        if (g.count == 2) {
            if (kick)
                emit_line(g.queue[0], v);
            g.count = 0;
        }
        break;
    case 2:
        if (g.count == 0) {
            g.queue[0] = v;
            g.count = 1;
        } else {
            if (kick)
                emit_line(g.queue[0], v);
            g.queue[0] = v;
        }
        break;
    case 3:
        if (g.count < 2) {
            g.queue[g.count++] = v;
        } else {
            if (kick)
                emit_tri(v, g.queue[0], g.queue[1]);
            g.count = 0;
        }
        break;
    case 4:
        if (g.count < 2) {
            g.queue[g.count++] = v;
        } else {
            if (kick)
                emit_tri(v, g.queue[0], g.queue[1]);
            g.queue[0] = g.queue[1];
            g.queue[1] = v;
        }
        break;
    case 5:
        if (g.count == 0) {
            g.fan0 = v;
            g.count = 1;
        } else if (g.count == 1) {
            g.queue[0] = v;
            g.count = 2;
        } else {
            if (kick)
                emit_tri(v, g.fan0, g.queue[0]);
            g.queue[0] = v;
        }
        break;
    case 6:
        if (g.count == 0) {
            g.queue[0] = v;
            g.count = 1;
        } else {
            if (kick)
                emit_sprite(g.queue[0], v);
            g.count = 0;
        }
        break;
    default:
        break;
    }
}

Vtx current_vertex(uint16_t x, uint16_t y, uint32_t z, uint8_t f)
{
    Vtx v;
    v.x = x;
    v.y = y;
    v.z = z;
    v.f = f;
    v.rgba = g.rgba;
    v.s = g.s;
    v.t = g.t;
    v.q = g.q;
    v.u = g.u;
    v.v = g.v;
    return v;
}

/* ---- Registers ------------------------------------------------------------------ */

void set_prim(uint32_t prim)
{
    const bool fullColor = (prim & pr::PRIM_FULL_COLOR) != 0;
    prim &= 0x7FF;
    if (prim != g.prim || fullColor != g.fullColor)
        g_dirty = true;
    g.prim = prim;
    g.fullColor = fullColor;
    g.count = 0;
}

/* The GS's CLUT load at a TEX0 / TEX2 write (CLD). */
void clut_load(uint64_t tex0)
{
    const uint32_t cld = (uint32_t)(tex0 >> 61) & 7;
    const uint32_t cbp = (uint32_t)(tex0 >> 37) & 0x3FFF;
    bool load = false;
    switch (cld) {
    case 1: load = true; break;
    case 2: load = true; g.cbp0 = cbp; break;
    case 3: load = true; g.cbp1 = cbp; break;
    case 4: load = cbp != g.cbp0; if (load) g.cbp0 = cbp; break;
    case 5: load = cbp != g.cbp1; if (load) g.cbp1 = cbp; break;
    default: break;
    }
    if (load) {
        flush();
        vram_clut_load(tex0, g.gen[gs::GEN_TEXCLUT]);
        g_dirty = true;
    }
}

void start_transfer(uint64_t trxdir)
{
    const uint32_t xdir = (uint32_t)(trxdir & 3);
    g_xfer.active = false;
    if (xdir == 3)
        return;
    if (xdir != 0) {
        log_once(xdir == 1 ? "gsr-xfer-l2h" : "gsr-xfer-l2l", "gsr: GS %s transfer in a GIF block: not done",
                 xdir == 1 ? "local -> host" : "local -> local");
        return;
    }
    g_xfer.dbp = (uint32_t)(g.bitbltbuf >> 32) & 0x3FFF;
    g_xfer.dbw = (uint32_t)(g.bitbltbuf >> 48) & 0x3F;
    g_xfer.dpsm = (uint32_t)(g.bitbltbuf >> 56) & 0x3F;
    g_xfer.dx = (int)((g.trxpos >> 32) & 0x7FF);
    g_xfer.dy = (int)((g.trxpos >> 48) & 0x7FF);
    g_xfer.w = (int)(g.trxreg & 0xFFF);
    g_xfer.h = (int)((g.trxreg >> 32) & 0xFFF);
    g_xfer.bytes = gstex::image_bytes(g_xfer.dpsm, (uint32_t)g_xfer.w, (uint32_t)g_xfer.h);
    g_xfer.data.clear();
    g_xfer.active = g_xfer.bytes > 0;
}

void image_data(const uint8_t *p, size_t bytes)
{
    if (!g_xfer.active)
        return;
    const size_t want = g_xfer.bytes - g_xfer.data.size();
    const size_t take = std::min(want, bytes);
    g_xfer.data.insert(g_xfer.data.end(), p, p + take);
    if (g_xfer.data.size() >= g_xfer.bytes) {
        flush();
        vram_upload(g_xfer.dbp, g_xfer.dbw, g_xfer.dpsm, g_xfer.dx, g_xfer.dy, g_xfer.w, g_xfer.h,
                    g_xfer.data.data(), g_xfer.data.size());
        g_xfer.active = false;
        g_dirty = true;
    }
}

void write_reg(uint32_t addr, uint64_t v)
{
    addr &= 0xFF;
    if (addr < 0x80 && g_addrReg[addr] >= 0) {
        const int c = g_addrCtx[addr];
        const int i = g_addrReg[addr];
        if (i == gs::REG_TEX2) {
            /* TEX2: PSM and the CLUT fields of TEX0 */
            const uint64_t mask = (0x3Full << 20) | (~0ull << 37);
            const uint64_t t0 = (g.ctx[c][gs::REG_TEX0] & ~mask) | (v & mask);
            g.ctx[c][gs::REG_TEX2] = v;
            if (t0 != g.ctx[c][gs::REG_TEX0])
                g_dirty = true;
            g.ctx[c][gs::REG_TEX0] = t0;
            clut_load(t0);
            return;
        }
        if (i == gs::REG_TEX0)
            clut_load(v);
        if (g.ctx[c][i] != v) {
            g.ctx[c][i] = v;
            g_dirty = true;
        }
        return;
    }
    if (addr < 0x80 && g_addrGen[addr] >= 0) {
        const int i = g_addrGen[addr];
        if (i == gs::GEN_TEXFLUSH) {
            /* what was drawn so far is what the next texture reads see: a
             * batch reading its own target ends (its copy taken again) */
            if (g_b.valid && g_b.tme) {
                flush();
                g_dirty = true;
            }
            return;
        }
        if (g.gen[i] != v) {
            g.gen[i] = v;
            g_dirty = true;
        }
        return;
    }
    switch (addr) {
    case A_PRIM:
        set_prim((uint32_t)v);
        break;
    case A_RGBAQ:
        g.rgba = (uint32_t)v;
        {
            const uint32_t qb = (uint32_t)(v >> 32);
            memcpy(&g.q, &qb, 4);
        }
        break;
    case A_ST: {
        const uint32_t sb = (uint32_t)v, tb = (uint32_t)(v >> 32);
        memcpy(&g.s, &sb, 4);
        memcpy(&g.t, &tb, 4);
        break;
    }
    case A_UV:
        g.u = (uint16_t)(v & 0x3FFF);
        g.v = (uint16_t)((v >> 16) & 0x3FFF);
        break;
    case A_FOG:
        g.fog = (uint8_t)(v >> 56);
        break;
    case A_XYZF2:
    case A_XYZF3:
        g.fog = (uint8_t)(v >> 56);
        vertex(current_vertex((uint16_t)v, (uint16_t)(v >> 16), (uint32_t)(v >> 32) & 0xFFFFFF, g.fog),
               addr == A_XYZF2);
        break;
    case A_XYZ2:
    case A_XYZ3:
        vertex(current_vertex((uint16_t)v, (uint16_t)(v >> 16), (uint32_t)(v >> 32), g.fog), addr == A_XYZ2);
        break;
    case A_PRMODE:
        if (g.prmode != v)
            g_dirty = true;
        g.prmode = v;
        break;
    case A_BITBLTBUF:
        g.bitbltbuf = v;
        break;
    case A_TRXPOS:
        g.trxpos = v;
        break;
    case A_TRXREG:
        g.trxreg = v;
        break;
    case A_TRXDIR:
        start_transfer(v);
        break;
    default:
        break;      /* SIGNAL, FINISH, LABEL, HWREG ... */
    }
}

/* ---- GIF blocks ------------------------------------------------------------------ */

float u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

void packed(uint32_t reg, const uint8_t *qw)
{
    uint32_t w[4];
    memcpy(w, qw, 16);
    uint64_t lo, hi;
    memcpy(&lo, qw, 8);
    memcpy(&hi, qw + 8, 8);
    switch (reg) {
    case 0x0:
        write_reg(A_PRIM, w[0] & 0x7FF);
        break;
    case 0x1:
        g.rgba = (w[0] & 0xFF) | ((w[1] & 0xFF) << 8) | ((w[2] & 0xFF) << 16) | ((w[3] & 0xFF) << 24);
        break;
    case 0x2:
        g.s = u2f(w[0]);
        g.t = u2f(w[1]);
        g.q = u2f(w[2]);
        break;
    case 0x3:
        g.u = (uint16_t)(w[0] & 0x3FFF);
        g.v = (uint16_t)(w[1] & 0x3FFF);
        break;
    case 0x4: {
        const bool adc = ((w[3] >> 15) & 1) != 0;
        g.fog = (uint8_t)((w[3] >> 4) & 0xFF);
        vertex(current_vertex((uint16_t)w[0], (uint16_t)w[1], (w[2] >> 4) & 0xFFFFFF, g.fog), !adc);
        break;
    }
    case 0x5: {
        const bool adc = ((w[3] >> 15) & 1) != 0;
        vertex(current_vertex((uint16_t)w[0], (uint16_t)w[1], w[2], g.fog), !adc);
        break;
    }
    case 0xA:
        g.fog = (uint8_t)((w[3] >> 4) & 0xFF);
        break;
    case 0xE:
        write_reg((uint32_t)(hi & 0xFF), lo);
        break;
    case 0xF:
    case 0xB:
        break;
    default:            /* TEX0_1/2, CLAMP_1/2, XYZF3, XYZ3: the low 64 bits */
        write_reg(reg, lo);
        break;
    }
}

void exec_gif(const CmdGif &c)
{
    const uint8_t *p = static_cast<const uint8_t *>(c.data);
    uint32_t left = c.qwc;
    if (p == nullptr)
        return;
    while (left > 0) {
        uint64_t lo, hi;
        memcpy(&lo, p, 8);
        memcpy(&hi, p + 8, 8);
        p += 16;
        left--;
        const uint32_t nloop = (uint32_t)(lo & 0x7FFF);
        const bool pre = ((lo >> 46) & 1) != 0;
        const uint32_t primField = (uint32_t)((lo >> 47) & 0x7FF);
        const uint32_t flg = (uint32_t)((lo >> 58) & 3);
        uint32_t nreg = (uint32_t)((lo >> 60) & 0xF);
        if (nreg == 0)
            nreg = 16;
        if (flg == 0) {
            if (pre)
                write_reg(A_PRIM, primField);
            for (uint32_t l = 0; l < nloop; l++)
                for (uint32_t r = 0; r < nreg; r++) {
                    if (left == 0)
                        return;
                    packed((uint32_t)((hi >> (4 * r)) & 0xF), p);
                    p += 16;
                    left--;
                }
        } else if (flg == 1) {
            const uint32_t total = nloop * nreg;
            const uint32_t qwords = (total + 1) / 2;
            if (qwords > left)
                return;
            for (uint32_t i = 0; i < total; i++) {
                const uint32_t reg = (uint32_t)((hi >> (4 * (i % nreg))) & 0xF);
                uint64_t v;
                memcpy(&v, p + 8 * i, 8);
                if (reg == 0xE || reg == 0xF)
                    continue;
                write_reg(reg, v);
            }
            p += 16 * qwords;
            left -= qwords;
        } else {
            const uint32_t q = std::min(nloop, left);
            image_data(p, (size_t)q * 16);
            p += 16 * q;
            left -= q;
        }
    }
}

void exec_regs(const CmdRegs &c)
{
    for (int i = 0; i < gs::REG_COUNT; i++)
        if (c.mask & (1ull << i))
            write_reg(kCtxAddr[i], c.reg[i]);
    for (int i = 0; i < gs::REG_COUNT; i++)
        if (c.mask & (1ull << (16 + i)))
            write_reg(kCtxAddr[i] + 1u, c.reg[i]);
    for (int i = 0; i < gs::GEN_COUNT; i++)
        if (c.mask & (1ull << (32 + i)))
            write_reg(kGenAddr[i], c.gen[i]);
}

void exec_prim(const CmdPrim &c)
{
    set_prim(c.prim);
    const pr::GsVertex *v = reinterpret_cast<const pr::GsVertex *>(&c + 1);
    for (int i = 0; i < c.n; i++) {
        g.rgba = v[i].rgba;
        g.u = v[i].u;
        g.v = v[i].v;
        g.fog = v[i].f;
        g.s = g.t = 0;
        g.q = 1;
        vertex(current_vertex(v[i].x, v[i].y, v[i].z, v[i].f), v[i].kick);
    }
}

/* ---- Effects ------------------------------------------------------------------- */

/* A lens-flare occlusion query (pgl_bridge.h PglrFlareQuery): the share of
 * the shape that passes the depth test, stored as the GS stores it.  The
 * GPU here cannot read its depth buffer back (OpenGL ES 2): the shape is
 * taken as unoccluded - the flare shows through what covers the sun
 * (docs/vita.md "Renderer"). */
void exec_flare_query(const PglrFlareQuery &q)
{
    flush();
    log_once("gsr-flare", "gsr: the lens flare's occlusion is not tested (always visible)");
    if (q.ztest == 0)
        return;
    Target *strip = target_for(q.resultBlock, 1, 0, 64, std::max(1, (int)q.resultH));
    if (strip == nullptr || q.q < 0)
        return;
    const uint32_t a = 0x80;
    const uint32_t cs = q.cs;
    const uint32_t r = std::min(255u, ((cs & 0xFF) * a) >> 7);
    const uint32_t gg = std::min(255u, (((cs >> 8) & 0xFF) * a) >> 7);
    const uint32_t b = std::min(255u, (((cs >> 16) & 0xFF) * a) >> 7);
    const uint32_t texel = r | gg << 8 | b << 16 | a << 24;
    gpu::target_write(strip->gpu, q.q & 63, q.q >> 6, 1, 1, &texel);
    strip->written = true;
    vram_upload(q.resultBlock, 1, 0, q.q & 63, q.q >> 6, 1, 1, &texel, 4);
}

void exec_half_blend(const CmdHalfBlend &c)
{
    flush();
    Target *t = target_for(c.base, c.fbw, c.psm, c.w, c.h);
    if (t == nullptr)
        return;
    if (c.begin) {
        if (g_halfSnap == nullptr || gpu::target_width(g_halfSnap) < c.w || gpu::target_height(g_halfSnap) < c.h) {
            gpu::target_destroy(g_halfSnap);
            g_halfSnap = gpu::target_create(std::max(c.w, 64), std::max(c.h, 64));
        }
        gpu::target_copy(t->gpu, 0, 0, c.w, c.h, g_halfSnap, 0, 0, c.w, c.h);
        g_halfTarget = t;
        return;
    }
    if (g_halfTarget != t || g_halfSnap == nullptr)
        return;
    gpu::half_blend(t->gpu, gpu::target_texture(g_halfSnap), c.w, c.h);
    g_halfTarget = nullptr;
}

void exec_pfx_color(const CmdPfxColor &c)
{
    flush();
    Target *src = target_find(c.src);
    Target *dst = target_for(c.dst, c.fbw, 0, c.w, c.h);
    if (src == nullptr || dst == nullptr) {
        log_once("gsr-pfx-color", "gsr: the colour correction's frame is not a target");
        return;
    }
    gpu::pfx_color(src->gpu, dst->gpu, c.w, c.h, c.curve, c.colR, c.colG, c.colB);
    dst->written = true;
}

} // namespace

/* ======================================================================== */

uint64_t frame_number() { return g_frame; }

void exec_init()
{
    memset(g_addrReg, -1, sizeof(g_addrReg));
    memset(g_addrCtx, 0, sizeof(g_addrCtx));
    memset(g_addrGen, -1, sizeof(g_addrGen));
    for (int i = 0; i < gs::REG_COUNT; i++) {
        g_addrReg[kCtxAddr[i]] = (int8_t)i;
        g_addrCtx[kCtxAddr[i]] = 0;
        g_addrReg[kCtxAddr[i] + 1] = (int8_t)i;
        g_addrCtx[kCtxAddr[i] + 1] = 1;
    }
    for (int i = 0; i < gs::GEN_COUNT; i++)
        g_addrGen[kGenAddr[i]] = (int8_t)i;
    /* the GS's power-up values that matter: PRMODECONT.AC 1, COLCLAMP on,
     * TEXA TA1 0x80 */
    g.gen[gs::GEN_PRMODECONT] = 1;
    g.gen[gs::GEN_COLCLAMP] = 1;
    g.gen[gs::GEN_TEXA] = 0x80ull << 32;
    g_dirty = true;
}

void exec_list(const CmdList &list, int depth)
{
    for (size_t i = 0; i < list.size(); i++) {
        const void *p = list.payload(i);
        switch (list.type(i)) {
        case CMD_REGS:
            exec_regs(*static_cast<const CmdRegs *>(p));
            break;
        case CMD_AD: {
            const CmdAd &c = *static_cast<const CmdAd *>(p);
            write_reg(c.addr, c.value);
            break;
        }
        case CMD_TARGET: {
            const CmdTarget &c = *static_cast<const CmdTarget *>(p);
            flush();
            target_size(c.base, c.fbw, c.psm, c.w, c.h);
            g_dirty = true;
            break;
        }
        case CMD_PRIM:
            exec_prim(*static_cast<const CmdPrim *>(p));
            break;
        case CMD_GIF:
            exec_gif(*static_cast<const CmdGif *>(p));
            break;
        case CMD_STRIP:
            vu1_strip(*static_cast<const CmdStrip *>(p));
            break;
        case CMD_TRI16:
            vu1_tri16(*static_cast<const CmdTri16 *>(p));
            break;
        case CMD_MODEL:
            vu1_model(*static_cast<const CmdModel *>(p));
            break;
        case CMD_UPLOAD: {
            const CmdUpload &c = *static_cast<const CmdUpload *>(p);
            flush();
            vram_upload(c.dbp, c.dbw, c.dpsm, c.dx, c.dy, c.w, c.h, c.data,
                        gstex::image_bytes(c.dpsm, (uint32_t)c.w, (uint32_t)c.h));
            g_dirty = true;
            break;
        }
        case CMD_TEX1_UPLOAD: {
            const CmdTex1 &c = *static_cast<const CmdTex1 *>(p);
            flush();
            vram_tex1_upload(c.img, c.vramBase, &c + 1);
            g_dirty = true;
            break;
        }
        case CMD_TEX_SOURCE: {
            const CmdTexSource &c = *static_cast<const CmdTexSource *>(p);
            flush();
            vram_texture_source(c.img, c.vramBase, c.tex0, c.img != nullptr ? &c + 1 : nullptr);
            g_dirty = true;
            break;
        }
        case CMD_READBACK:
            flush();
            vram_readback(*static_cast<const CmdReadback *>(p));
            break;
        case CMD_SUBCALL: {
            const CmdList *sub = sub_list(static_cast<const CmdSubcall *>(p)->key);
            if (sub != nullptr && sub != &list && depth < 8)
                exec_list(*sub, depth + 1);
            break;
        }
        case CMD_PFX_COLOR:
            exec_pfx_color(*static_cast<const CmdPfxColor *>(p));
            break;
        case CMD_PFX_SPLIT:
            flush();
            vram_split_planes(*static_cast<const CmdPfxSplit *>(p));
            g_dirty = true;
            break;
        case CMD_FLARE_QUERY:
            exec_flare_query(*static_cast<const PglrFlareQuery *>(p));
            break;
        case CMD_HALF_BLEND:
            exec_half_blend(*static_cast<const CmdHalfBlend *>(p));
            g_dirty = true;
            break;
        case CMD_DESIGN:
            break;          /* (the texel centres of an upscaled picture: the GS's own here) */
        case CMD_LINE_WIDTH:
            flush();
            g_lineWidth = static_cast<const CmdLineWidth *>(p)->px;
            break;
        }
    }
}

void exec_flush()
{
    flush();
    g_lineWidth = 1.0f;
    g_frame++;
}

/* ---- The VU1's output ------------------------------------------------------------ */

void exec_vu1_begin(uint32_t prim)
{
    flush();
    set_prim(prim);
    ensure_state();
    Vu1View &v = g_vu1View;
    v.skip = g_b.skip;
    v.ofx = g_b.ofx;
    v.ofy = g_b.ofy;
    v.zpsm = g_b.zpsm;
    v.texW = g_b.tme ? g_b.texW : 1.0f;
    v.texH = g_b.tme ? g_b.texH : 1.0f;
    v.tme = g_b.tme;
    v.iip = g_b.iip;
    v.fge = g_b.ds.fog;
}

const Vu1View &exec_vu1_view() { return g_vu1View; }

void exec_vu1_triangles(const gpu::Vertex *v, int n)
{
    if (g_b.skip || n < 3)
        return;
    g_b.verts.insert(g_b.verts.end(), v, v + (n - n % 3));
}

/* ---- Presentation -------------------------------------------------------------- */

void present(uint32_t fbBlock, uint32_t, uint32_t, int dx, int dy, int dw, int dh, float aspect)
{
    flush();
    Target *t = target_find(fbBlock);
    if (t == nullptr || dw <= 0 || dh <= 0) {
        gpu::present_black();
        return;
    }
    int sw, sh;
    gpu::screen_size(&sw, &sh);
    /* a race view with a picture aspect of its own fills the screen; the
     * 4:3 pictures (the menus) between bars */
    int ow = sw, oh = sh;
    if (aspect <= 0.0f) {
        ow = std::min(sw, (int)std::lround(sh * 4.0 / 3.0));
        oh = sh;
    }
    gpu::present(t->gpu, dx, dy, std::min(dw, t->w - dx), std::min(dh, t->h - dy), (sw - ow) / 2, (sh - oh) / 2,
                 ow, oh);
}

} /* namespace gsr */
