/* vita_render_test - the Vita renderer (src/engine/pgl/vita) on a
 * development host's GPU (Mesa's OpenGL ES 2 through EGL, no window), its
 * pictures checked against the GS's own arithmetic (pgl_state_gs.h's
 * reference evaluation: gsBlendChannel, texFuncColor, fogChannel) and
 * against what the GS's rasterization rules give.
 *
 * Every case goes through the bridge as pgl calls it (pgl_bridge.h: the
 * registers as A+D writes, primitives, uploads, a readback), the frame
 * kicked, the pixels read back as the game would read them.
 *
 *   vita_render_test            all cases; exit status 0 when all pass
 *   vita_render_test -v         and every check's values
 *   vita_render_test --png DIR  the pictures of the cases (PPM) too */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#include "engine/pgl/native/gs_tex_format.h"
#include "engine/pgl/native/pgl_bridge.h"
#include "engine/pgl/native/pgl_state_gs.h"
#include "engine/pgl/vita/gsr_gpu.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace gs = pgl::gs;

namespace {

bool g_verbose = false;
std::string g_ppmDir;
int g_checks = 0, g_failures = 0;

/* ---- GS register values ---------------------------------------------------------- */

enum : uint32_t {
    PRIM = 0x00, RGBAQ = 0x01, ST = 0x02, UV = 0x03, XYZF2 = 0x04, XYZ2 = 0x05, TEX0_1 = 0x06,
    CLAMP_1 = 0x08, FOG = 0x0A, TEX1_1 = 0x14, XYOFFSET_1 = 0x18, PRMODECONT = 0x1A, TEXA = 0x3B,
    FOGCOL = 0x3D, TEXFLUSH = 0x3F, SCISSOR_1 = 0x40, ALPHA_1 = 0x42, COLCLAMP = 0x46, TEST_1 = 0x47,
    FBA_1 = 0x4A, FRAME_1 = 0x4C, ZBUF_1 = 0x4E
};

uint64_t frame(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t fbmsk = 0)
{
    return fbp | (uint64_t)fbw << 16 | (uint64_t)psm << 24 | (uint64_t)fbmsk << 32;
}
uint64_t zbuf(uint32_t zbp, uint32_t psm, bool zmsk) { return zbp | (uint64_t)psm << 24 | (uint64_t)zmsk << 32; }
uint64_t scissor(int x0, int x1, int y0, int y1)
{
    return (uint64_t)x0 | (uint64_t)x1 << 16 | (uint64_t)y0 << 32 | (uint64_t)y1 << 48;
}
uint64_t test(bool ate, int atst, int aref, int afail, bool zte, int ztst, bool date = false, bool datm = false)
{
    return (uint64_t)ate | (uint64_t)atst << 1 | (uint64_t)aref << 4 | (uint64_t)afail << 12 |
           (uint64_t)date << 14 | (uint64_t)datm << 15 | (uint64_t)zte << 16 | (uint64_t)ztst << 17;
}
uint64_t alpha(int a, int b, int c, int d, int fix)
{
    return (uint64_t)a | (uint64_t)b << 2 | (uint64_t)c << 4 | (uint64_t)d << 6 | (uint64_t)fix << 32;
}
uint64_t rgbaq(uint32_t rgba, float q = 1.0f)
{
    uint32_t qb;
    memcpy(&qb, &q, 4);
    return rgba | (uint64_t)qb << 32;
}
uint64_t st(float s, float t)
{
    uint32_t a, b;
    memcpy(&a, &s, 4);
    memcpy(&b, &t, 4);
    return a | (uint64_t)b << 32;
}
uint64_t xyz(float x, float y, uint32_t z) { return (uint64_t)(x * 16) | (uint64_t)(y * 16) << 16 | (uint64_t)z << 32; }
uint64_t uv(float u, float v) { return (uint64_t)(u * 16) | (uint64_t)(v * 16) << 16; }
uint32_t rgba(int r, int g, int b, int a) { return (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (uint32_t)a << 24; }

constexpr int W = 64, H = 64;               /* the test frame */
constexpr uint32_t kFbp = 0;                /* at block 0 */
constexpr uint32_t kZbp = 100;              /* (pages) */

void ad(uint32_t reg, uint64_t v) { pglr_ad(reg, v); }

/* The common state: the frame (64 x 64 CT32), no Z, no test, no blend. */
void base_state()
{
    ad(FRAME_1, frame(kFbp, 1, 0));
    ad(ZBUF_1, zbuf(kZbp, 0, true));
    ad(XYOFFSET_1, 0);
    ad(SCISSOR_1, scissor(0, W - 1, 0, H - 1));
    ad(TEST_1, test(false, 1, 0, 0, true, 1));
    ad(ALPHA_1, alpha(0, 1, 0, 1, 0));
    ad(FBA_1, 0);
    ad(COLCLAMP, 1);
    ad(PRMODECONT, 1);
}

void sprite(float x0, float y0, float x1, float y1, uint32_t color, uint32_t prim = 6, uint32_t z = 0)
{
    ad(PRIM, prim);
    ad(RGBAQ, rgbaq(color));
    ad(XYZ2, xyz(x0, y0, z));
    ad(XYZ2, xyz(x1, y1, z));
}

void fill(uint32_t color)
{
    ad(TEST_1, test(false, 1, 0, 0, true, 1));
    ad(ALPHA_1, alpha(0, 1, 0, 1, 0));
    sprite(0, 0, W, H, color, 6);
}

/* Runs a frame of draw() and reads the frame back. */
std::vector<uint32_t> run(const std::function<void()> &draw, const char *name = nullptr)
{
    std::vector<uint32_t> px((size_t)W * H, 0xDEADBEEF);
    pglr_begin_frame();
    pglr_target(kFbp, 1, 0, W, H);
    base_state();
    draw();
    pglr_readback(kFbp, 1, 0, 0, 0, W, H, px.data(), nullptr, 0, 0);
    pglr_end_frame();
    pglr_kick();
    if (name != nullptr && !g_ppmDir.empty()) {
        std::string path = g_ppmDir + "/" + name + ".ppm";
        if (FILE *f = fopen(path.c_str(), "wb")) {
            fprintf(f, "P6\n%d %d\n255\n", W, H);
            for (uint32_t c : px) {
                const uint8_t b[3] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16)};
                fwrite(b, 1, 3, f);
            }
            fclose(f);
        }
    }
    return px;
}

uint32_t at(const std::vector<uint32_t> &px, int x, int y) { return px[(size_t)y * W + x]; }

void check(bool ok, const char *what, const std::string &detail = "")
{
    g_checks++;
    if (!ok)
        g_failures++;
    if (!ok || g_verbose)
        printf("  %s %s%s%s\n", ok ? "ok  " : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
}

std::string hex(uint32_t v)
{
    char b[16];
    snprintf(b, sizeof(b), "%08X", v);
    return b;
}

/* channel distance */
int diff(uint32_t a, uint32_t b, int ch)
{
    return std::abs((int)((a >> (8 * ch)) & 0xFF) - (int)((b >> (8 * ch)) & 0xFF));
}

void check_px(const std::vector<uint32_t> &px, int x, int y, uint32_t want, const char *what, int tol = 0,
              bool alphaToo = true)
{
    const uint32_t got = at(px, x, y);
    bool ok = true;
    for (int ch = 0; ch < (alphaToo ? 4 : 3); ch++)
        ok = ok && diff(got, want, ch) <= tol;
    char d[96];
    snprintf(d, sizeof(d), "(%d,%d) got %s want %s", x, y, hex(got).c_str(), hex(want).c_str());
    check(ok, what, d);
}

/* ---- The cases ---------------------------------------------------------------- */

void case_sprite_coverage()
{
    printf("sprite coverage (the GS's pixel-centre rule)\n");
    const uint32_t c = rgba(200, 100, 50, 0x80);
    auto px = run([&] {
        fill(0);
        sprite(10, 20, 30, 25, c);              /* pixels x 10..29, y 20..24 */
        sprite(40.5f, 40.5f, 42.5f, 42.5f, c);  /* half pixels: x 41..42, y 41..42 */
    }, "coverage");
    check_px(px, 10, 20, c, "top-left corner in");
    check_px(px, 29, 24, c, "bottom-right corner in");
    check_px(px, 30, 22, 0, "right edge out");
    check_px(px, 20, 25, 0, "bottom edge out");
    check_px(px, 9, 22, 0, "left of it out");
    check_px(px, 41, 41, c, "half-pixel sprite: (41,41) in");
    check_px(px, 40, 40, 0, "half-pixel sprite: (40,40) out");
    check_px(px, 42, 42, c, "half-pixel sprite: (42,42) in");
    check_px(px, 43, 42, 0, "half-pixel sprite: (43,42) out");
}

void case_gouraud()
{
    printf("Gouraud triangle (screen-linear colour)\n");
    auto px = run([&] {
        fill(0);
        ad(PRIM, 3 | 0x8);                      /* TRIANGLE, IIP */
        ad(RGBAQ, rgbaq(rgba(0, 0, 0, 0x80)));
        ad(XYZ2, xyz(0, 0, 0));
        ad(RGBAQ, rgbaq(rgba(255, 0, 0, 0x80)));
        ad(XYZ2, xyz(64, 0, 0));
        ad(RGBAQ, rgbaq(rgba(0, 255, 0, 0x80)));
        ad(XYZ2, xyz(0, 64, 0));
    }, "gouraud");
    /* at (16, 8): the barycentrics (16/64, 8/64) */
    const int r = (int)std::floor(255.0 * 16 / 64), g = (int)std::floor(255.0 * 8 / 64);
    check_px(px, 16, 8, rgba(r, g, 0, 0x80), "interpolated colour", 1);
    check_px(px, 40, 40, 0, "outside the triangle");
    printf("flat triangle (the kicking vertex's colour)\n");
    px = run([&] {
        fill(0);
        ad(PRIM, 3);                            /* TRIANGLE, flat */
        ad(RGBAQ, rgbaq(rgba(255, 0, 0, 0x80)));
        ad(XYZ2, xyz(0, 0, 0));
        ad(RGBAQ, rgbaq(rgba(0, 255, 0, 0x80)));
        ad(XYZ2, xyz(64, 0, 0));
        ad(RGBAQ, rgbaq(rgba(0, 0, 255, 0x80)));
        ad(XYZ2, xyz(0, 64, 0));
    });
    check_px(px, 5, 5, rgba(0, 0, 255, 0x80), "flat colour");
}

/* An 8 x 8 CT32 texture of distinct texels at block 1000 */
uint32_t texel(int u, int v) { return rgba(u * 30 + 5, v * 30 + 7, (u ^ v) * 20 + 3, 0x40 + 8 * u + v); }

void upload_texture()
{
    std::vector<uint32_t> t(64);
    for (int v = 0; v < 8; v++)
        for (int u = 0; u < 8; u++)
            t[(size_t)v * 8 + u] = texel(u, v);
    pglr_upload(1000, 1, 0, 0, 0, 8, 8, t.data(), 1);
}

uint64_t tex0(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th, bool tcc, uint32_t tfx,
              uint32_t cbp = 0, uint32_t cpsm = 0, uint32_t cld = 0)
{
    gstex::Tex0 t;
    t.tbp0 = tbp;
    t.tbw = tbw;
    t.psm = psm;
    t.tw = tw;
    t.th = th;
    t.tcc = tcc;
    t.tfx = tfx;
    t.cbp = cbp;
    t.cpsm = cpsm;
    t.cld = cld;
    return t.encode();
}

void case_texture()
{
    printf("textured sprites (UV, CT32, every texture function)\n");
    upload_texture();
    const uint32_t col = rgba(0x80, 0x40, 0xC0, 0x60);
    for (uint32_t tfx = 0; tfx < 4; tfx++)
        for (int tcc = 0; tcc < 2; tcc++) {
            auto px = run([&] {
                fill(0);
                ad(TEX0_1, tex0(1000, 1, 0, 3, 3, tcc != 0, tfx));
                ad(TEX1_1, 0);                  /* nearest */
                ad(CLAMP_1, 1 | 1 << 2);        /* clamp */
                ad(PRIM, 6 | 0x10 | 0x100);     /* SPRITE TME FST */
                ad(RGBAQ, rgbaq(col));
                ad(UV, uv(0, 0));
                ad(XYZ2, xyz(0, 0, 0));
                ad(UV, uv(8, 8));
                ad(XYZ2, xyz(8, 8, 0));
            });
            for (int y = 0; y < 8; y += 3)
                for (int x = 0; x < 8; x += 3) {
                    const uint32_t t = texel(x, y);
                    uint32_t want = 0;
                    for (int ch = 0; ch < 3; ch++) {
                        const int c = gs::texFuncColor((uint8_t)tfx, (t >> (8 * ch)) & 0xFF, (col >> (8 * ch)) & 0xFF,
                                                       col >> 24);
                        want |= (uint32_t)std::min(c, 255) << (8 * ch);
                    }
                    want |= (uint32_t)std::min(gs::texFuncAlpha((uint8_t)tfx, tcc != 0, t >> 24, col >> 24), 255) << 24;
                    char what[64];
                    snprintf(what, sizeof(what), "TFX %u TCC %d texel (%d,%d)", tfx, tcc, x, y);
                    check_px(px, x, y, want, what);
                }
        }
    printf("textured triangle (STQ, perspective)\n");
    auto px = run([&] {
        fill(0);
        ad(TEX0_1, tex0(1000, 1, 0, 3, 3, true, 1));    /* DECAL */
        ad(TEX1_1, 0);
        ad(CLAMP_1, 1 | 1 << 2);
        ad(PRIM, 6 | 0x10);                             /* SPRITE TME, STQ */
        ad(RGBAQ, rgbaq(rgba(0x80, 0x80, 0x80, 0x80), 2.0f));
        ad(ST, st(0, 0));                               /* S Q, T Q */
        ad(XYZ2, xyz(0, 0, 0));
        ad(RGBAQ, rgbaq(rgba(0x80, 0x80, 0x80, 0x80), 2.0f));
        ad(ST, st(2.0f, 2.0f));                         /* S = 1 at Q 2 */
        ad(XYZ2, xyz(16, 16, 0));
    }, "stq");
    check_px(px, 3, 5, texel(1, 2), "STQ sprite texel (1,2) at 2x zoom");
}

void case_clut()
{
    printf("indexed texture (T8 through a CT32 CLUT, CSM1)\n");
    std::vector<uint8_t> idx(64);
    for (int i = 0; i < 64; i++)
        idx[(size_t)i] = (uint8_t)(i * 3 + 1);
    pglr_upload(2000, 1, 0x13, 0, 0, 8, 8, idx.data(), 1);         /* T8 8 x 8 */
    std::vector<uint32_t> clut(256);
    for (int i = 0; i < 256; i++)
        clut[(size_t)i] = rgba(i, 255 - i, (i * 7) & 0xFF, 0x80);
    pglr_upload(2100, 1, 0, 0, 0, 16, 16, clut.data(), 1);         /* the CLUT: 16 x 16 CT32 */
    auto px = run([&] {
        fill(0);
        ad(TEX0_1, tex0(2000, 1, 0x13, 3, 3, true, 1, 2100, 0, 1));  /* DECAL, CLD 1 */
        ad(TEX1_1, 0);
        ad(CLAMP_1, 1 | 1 << 2);
        ad(PRIM, 6 | 0x10 | 0x100);
        ad(RGBAQ, rgbaq(rgba(0x80, 0x80, 0x80, 0x80)));
        ad(UV, uv(0, 0));
        ad(XYZ2, xyz(0, 0, 0));
        ad(UV, uv(8, 8));
        ad(XYZ2, xyz(8, 8, 0));
    }, "clut");
    /* CSM1: the CLUT's entries in the GS's swizzled order (entry i of the
     * index at gs_tex_layout.h clut_csm1_position) */
    for (int y = 0; y < 8; y += 3)
        for (int x = 0; x < 8; x += 3) {
            const uint32_t i = idx[(size_t)y * 8 + x];
            /* the 16 x 16 CT32 upload holds entry e at (e % 16, e / 16) of the
             * GS's CSM1 arrangement: bits 3 and 4 of the index swapped */
            const uint32_t pos = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
            char what[48];
            snprintf(what, sizeof(what), "index %u at (%d,%d)", i, x, y);
            check_px(px, x, y, clut[pos], what);
        }
}

/* The blend: every A, B, D selector with C = As, C = FIX, over Cd, with As
 * up to 0xFF and FIX above 0x80 - against gsBlendChannel; the frame's alpha
 * the source's (the GS never blends it). */
void case_blend()
{
    printf("blend (A, B, D x C = As / FIX against the GS's arithmetic)\n");
    const uint32_t cd = rgba(90, 200, 30, 0x55);
    const int alphas[3] = {0x20, 0x80, 0xC0};
    for (int c = 0; c < 3; c += 2) {
        for (int fixOrA = 0; fixOrA < 3; fixOrA++) {
            for (int a = 0; a < 3; a++)
                for (int b = 0; b < 3; b++)
                    for (int d = 0; d < 3; d++) {
                        const int as = c == 0 ? alphas[fixOrA] : 0x60;
                        const int fix = c == 2 ? alphas[fixOrA] : 0;
                        const uint32_t cs = rgba(180, 60, 250, as);
                        auto px = run([&] {
                            fill(cd);
                            ad(ALPHA_1, alpha(a, b, c, d, fix));
                            ad(TEST_1, test(false, 1, 0, 0, true, 1));
                            sprite(0, 0, 8, 8, cs, 6 | 0x40);      /* SPRITE ABE */
                        });
                        gs::Alpha al;
                        al.a = (uint8_t)a;
                        al.b = (uint8_t)b;
                        al.c = (uint8_t)c;
                        al.d = (uint8_t)d;
                        al.fix = (uint8_t)fix;
                        const gs::Blend bl = gs::translateBlend(al, true);
                        /* C = As above 0x80 (a weight above 1.0): a blend
                         * factor stops at 1.0 - the PC renderer's too (its
                         * second output saturate(C)).  Against its
                         * fixed-function evaluation (nativeBlendChannel)
                         * there; against the GS's own everywhere else */
                        const bool overOne = c == 0 && as > 0x80;
                        uint32_t want = 0;
                        for (int ch = 0; ch < 3; ch++) {
                            const int s = (cs >> (8 * ch)) & 0xFF, dd = (cd >> (8 * ch)) & 0xFF;
                            /* (the "Cs (1 + C)" form's shader takes C at most 1.0:
                             * pgl_d3d.cpp ps_body premul 1, the GS's result at C 0x80) */
                            const int v = !overOne ? gs::gsBlendChannel(al, s, dd, as, cd >> 24, true)
                                        : bl.premul == gs::ColorPremul::OnePlusC
                                            ? gs::gsBlendChannel(al, s, dd, 0x80, cd >> 24, true)
                                            : (int)std::lround(gs::nativeBlendChannel(bl, s, dd, as, cd >> 24));
                            want |= (uint32_t)v << (8 * ch);
                        }
                        want |= (uint32_t)as << 24;
                        char what[96];
                        snprintf(what, sizeof(what), "A%d B%d C%d D%d %s %02X%s%s", a, b, c, d, c == 0 ? "As" : "FIX",
                                 c == 0 ? as : fix, bl.exact ? "" : " (inexact form)",
                                 overOne ? " (vs the PC's fixed-function result)" : "");
                        /* (rounding of the fixed-function forms: one unit, as
                         * the PC renderer's; a form marked inexact by
                         * translateBlend is reported, not failed) */
                        if (bl.exact)
                            check_px(px, 4, 4, want, what, 1);
                        else if (g_verbose)
                            printf("  info %s: got %s want %s\n", what, hex(at(px, 4, 4)).c_str(), hex(want).c_str());
                    }
        }
    }
}

void case_alpha_test()
{
    printf("alpha test (ATST, AFAIL)\n");
    const uint32_t bg = rgba(10, 20, 30, 0x11);
    /* two sprites: alpha 0x30 and 0x70, test GEQUAL 0x50 */
    for (int afail = 0; afail < 4; afail++) {
        auto px = run([&] {
            fill(bg);
            ad(ZBUF_1, zbuf(kZbp, 0, false));
            ad(TEST_1, test(true, 5, 0x50, afail, true, 1));
            sprite(0, 0, 8, 8, rgba(200, 0, 0, 0x30), 6, 0x1000);
            sprite(8, 0, 16, 8, rgba(0, 200, 0, 0x70), 6, 0x1000);
        });
        check_px(px, 12, 4, rgba(0, 200, 0, 0x70), "passing pixel written");
        uint32_t want = bg;
        if (afail == 1)
            want = rgba(200, 0, 0, 0x30);                       /* FB_ONLY: colour and alpha */
        else if (afail == 3)
            want = rgba(200, 0, 0, 0x11);                       /* RGB_ONLY */
        char what[40];
        snprintf(what, sizeof(what), "failing pixel, AFAIL %d", afail);
        check_px(px, 4, 4, want, what);
    }
}

void case_depth()
{
    printf("depth test (ZTST GEQUAL, Z24)\n");
    auto px = run([&] {
        fill(0);
        ad(ZBUF_1, zbuf(kZbp, 1, false));                       /* Z24, written */
        ad(TEST_1, test(false, 1, 0, 0, true, 1));              /* ALWAYS: the clear */
        sprite(0, 0, W, H, 0, 6, 0);
        ad(TEST_1, test(false, 1, 0, 0, true, 2));              /* GEQUAL */
        sprite(0, 0, 32, 32, rgba(255, 0, 0, 0x80), 6, 0x800000);
        sprite(16, 16, 48, 48, rgba(0, 0, 255, 0x80), 6, 0x400000);   /* behind */
        sprite(24, 0, 32, 8, rgba(0, 255, 0, 0x80), 6, 0x800000);     /* equal: passes */
    }, "depth");
    check_px(px, 20, 20, rgba(255, 0, 0, 0x80), "nearer kept");
    check_px(px, 40, 40, rgba(0, 0, 255, 0x80), "farther where nothing nearer");
    check_px(px, 28, 4, rgba(0, 255, 0, 0x80), "equal depth passes GEQUAL");
}

void case_fog()
{
    printf("fog\n");
    auto px = run([&] {
        fill(0);
        ad(FOGCOL, 40 | 80 << 8 | 160 << 16);
        ad(PRIM, 6 | 0x20);                                     /* SPRITE FGE */
        ad(RGBAQ, rgbaq(rgba(200, 100, 0, 0x80)));
        ad(XYZF2, xyz(0, 0, 0) | (uint64_t)0x60 << 56);
        ad(XYZF2, xyz(8, 8, 0) | (uint64_t)0x60 << 56);
    });
    uint32_t want = (uint32_t)0x80 << 24;
    const uint32_t c = rgba(200, 100, 0, 0), f = 40 | 80 << 8 | 160 << 16;
    for (int ch = 0; ch < 3; ch++)
        want |= (uint32_t)gs::fogChannel((c >> (8 * ch)) & 0xFF, 0x60, (f >> (8 * ch)) & 0xFF) << (8 * ch);
    check_px(px, 4, 4, want, "fogged colour", 1);
}

void case_fbmsk_fba()
{
    printf("FBMSK and FBA\n");
    auto px = run([&] {
        fill(rgba(1, 2, 3, 4));
        ad(FRAME_1, frame(kFbp, 1, 0, 0x0000FF00));             /* green kept */
        ad(FBA_1, 1);
        sprite(0, 0, 8, 8, rgba(100, 110, 120, 0x10));
    });
    check_px(px, 4, 4, rgba(100, 2, 120, 0x90), "green masked, FBA ORs 0x80");
}

void case_date()
{
    printf("destination alpha test (DATE / DATM)\n");
    auto px = run([&] {
        fill(rgba(0, 0, 0, 0x00));
        sprite(0, 0, 8, 16, rgba(0, 0, 0, 0x80));               /* left half: bit 7 set */
        ad(TEST_1, test(false, 1, 0, 0, true, 1, true, true)); /* pass where set */
        sprite(0, 0, 16, 16, rgba(250, 0, 0, 0x80));
    });
    check_px(px, 4, 4, rgba(250, 0, 0, 0x80), "drawn where the destination's bit 7 is 1");
    check_px(px, 12, 4, rgba(0, 0, 0, 0x00), "kept where it is 0");
}

void case_render_to_texture()
{
    printf("render to texture (a buffer drawn, then sampled)\n");
    auto px = run([&] {
        /* into the buffer at block 4096 (128 x 64), then onto the frame */
        pglr_target(4096, 2, 0, 128, 64);
        ad(FRAME_1, frame(4096 / 32, 2, 0));
        ad(SCISSOR_1, scissor(0, 127, 0, 63));
        sprite(0, 0, 128, 64, rgba(0, 0, 0, 0x80));
        sprite(2, 3, 4, 5, rgba(77, 88, 99, 0x80));             /* texels (2..3, 3..4) */
        ad(FRAME_1, frame(kFbp, 1, 0));
        ad(SCISSOR_1, scissor(0, W - 1, 0, H - 1));
        fill(0);
        ad(TEX0_1, tex0(4096, 2, 0, 7, 6, true, 1));           /* DECAL, 128 x 64 */
        ad(TEX1_1, 0);
        ad(CLAMP_1, 1 | 1 << 2);
        ad(PRIM, 6 | 0x10 | 0x100);
        ad(RGBAQ, rgbaq(rgba(0x80, 0x80, 0x80, 0x80)));
        ad(UV, uv(0, 0));
        ad(XYZ2, xyz(10, 10, 0));
        ad(UV, uv(16, 16));
        ad(XYZ2, xyz(26, 26, 0));
    }, "rtt");
    check_px(px, 12, 13, rgba(77, 88, 99, 0x80), "the drawn texel read back through the texture");
    check_px(px, 10, 10, rgba(0, 0, 0, 0x80), "its neighbour");
}

void case_gif()
{
    printf("GIF block (PACKED: PRIM, RGBAQ, XYZ2; A+D)\n");
    /* a GIF tag: NLOOP 2, EOP, PRE, PRIM sprite, PACKED, NREG 2 (RGBAQ, XYZ2) */
    std::vector<uint64_t> q;
    auto tag = [&](uint32_t nloop, bool pre, uint32_t prim, uint32_t flg, uint32_t nreg, uint64_t regs) {
        q.push_back((uint64_t)nloop | 1ull << 15 | (uint64_t)pre << 46 | (uint64_t)prim << 47 |
                    (uint64_t)flg << 58 | (uint64_t)nreg << 60);
        q.push_back(regs);
    };
    tag(1, false, 0, 0, 1, 0xE);                                /* A+D: the scissor */
    q.push_back(scissor(0, W - 1, 0, H - 1));
    q.push_back(SCISSOR_1);
    tag(2, true, 6, 0, 2, 0x51);                                /* RGBAQ, XYZ2 */
    for (int i = 0; i < 2; i++) {
        q.push_back(33 | (uint64_t)66 << 32);                   /* R, G */
        q.push_back(99 | (uint64_t)0x80 << 32);                 /* B, A */
        q.push_back((uint64_t)(i ? 20 * 16 : 4 * 16) | (uint64_t)(i ? 20 * 16 : 4 * 16) << 32);
        q.push_back(0);
    }
    auto px = run([&] {
        fill(0);
        pglr_gif(q.data(), (uint32_t)(q.size() / 2), 0);
    });
    check_px(px, 10, 10, rgba(33, 66, 99, 0x80), "sprite from the GIF block");
    check_px(px, 21, 21, 0, "outside it");
}

void case_strip()
{
    printf("VU1 strip (transform, projection, Z from w)\n");
    /* a combined matrix of a perspective camera at the origin looking down
     * +z: x' = x, y' = y, w = z; viewport x = 32 + 16 x / w, y likewise */
    PglrVu1 vu = {};
    const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0};
    memcpy(vu.m, m, sizeof(m));
    vu.viewScale[0] = 16;
    vu.viewScale[1] = 16;
    vu.viewScale[2] = -1000;
    vu.viewScale[3] = 0;
    vu.viewCenter[0] = 32;
    vu.viewCenter[1] = 32;
    vu.viewCenter[2] = 0x800000;
    vu.viewCenter[3] = 255;
    vu.limits[3] = 1e30f;
    vu.prog = 0x320;
    /* a quad at z = 2: x, y in -1..1 -> screen 24..40 */
    static const float xyzs[12] = {-1, -1, 2, 1, -1, 2, -1, 1, 2, 1, 1, 2};
    static const uint32_t cols[4] = {rgba(255, 255, 255, 0x80), rgba(255, 255, 255, 0x80),
                                     rgba(255, 255, 255, 0x80), rgba(255, 255, 255, 0x80)};
    auto px = run([&] {
        fill(0);
        pglr_strip(&vu, 4 | 0x8, xyzs, nullptr, cols, 0, 4, nullptr, 0, 0);
    }, "strip");
    check_px(px, 32, 32, rgba(255, 255, 255, 0x80), "the quad's centre");
    check_px(px, 24, 24, rgba(255, 255, 255, 0x80), "its corner (24,24)");
    check_px(px, 23, 32, 0, "left of it");
    check_px(px, 40, 32, 0, "right of it (x 40 not covered)");
    /* culled: + 0xA culls this winding */
    vu.prog = 0x320 + 0x0A;
    auto px2 = run([&] {
        fill(0);
        pglr_strip(&vu, 4 | 0x8, xyzs, nullptr, cols, 0, 4, nullptr, 0, 0);
    });
    vu.prog = 0x320 + 0x14;
    auto px3 = run([&] {
        fill(0);
        pglr_strip(&vu, 4 | 0x8, xyzs, nullptr, cols, 0, 4, nullptr, 0, 0);
    });
    check((at(px2, 32, 32) == 0) != (at(px3, 32, 32) == 0), "the two culling programs keep opposite windings",
          hex(at(px2, 32, 32)) + " / " + hex(at(px3, 32, 32)));
    printf("VU1 clipper (a triangle through the camera plane)\n");
    static const float through[9] = {-1, -1, 2, 1, -1, 2, 0, 1, -1};   /* the third behind the camera */
    vu.prog = 0x320;
    auto px5 = run([&] {
        fill(0);
        pglr_strip(&vu, 4 | 0x8, through, nullptr, cols, 0, 3, nullptr, 0, 0);
    }, "clip");
    check_px(px5, 32, 26, rgba(255, 255, 255, 0x80), "the part in front drawn");
    check_px(px5, 32, 50, 0, "nothing beyond the guard band's projection");
}

void case_present()
{
    printf("presentation (the GS's row 0 at the top, 4:3 between bars)\n");
    run([&] {
        fill(0);
        sprite(0, 0, W, H / 2, rgba(255, 0, 0, 0x80));
        sprite(0, H / 2, W, H, rgba(0, 0, 255, 0x80));
    });
    pglr_display(kFbp, 0, 1, 0, 0, W, H);
    int sw, sh;
    gsr::gpu::screen_size(&sw, &sh);
    auto screen = [&](int x, int y) {
        uint32_t c = 0;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glReadPixels(x, sh - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &c);
        return c & 0x00FFFFFFu;
    };
    const int barW = (sw - (int)std::lround(sh * 4.0 / 3.0)) / 2;
    char d[64];
    snprintf(d, sizeof(d), "%s", hex(screen(sw / 2, sh / 4)).c_str());
    check(screen(sw / 2, sh / 4) == 0x0000FF, "the top of the screen is the buffer's top (red)", d);
    snprintf(d, sizeof(d), "%s", hex(screen(sw / 2, sh * 3 / 4)).c_str());
    check(screen(sw / 2, sh * 3 / 4) == 0xFF0000, "the bottom is its bottom (blue)", d);
    snprintf(d, sizeof(d), "bar %d px: %s", barW, hex(screen(barW / 2, sh / 2)).c_str());
    check(barW > 0 && screen(barW / 2, sh / 2) == 0, "a black bar beside the 4:3 picture", d);
    check(screen(barW + 4, sh / 4) == 0x0000FF, "the picture starts after the bar");
}

/* ---- EGL ------------------------------------------------------------------------ */

EGLDisplay g_dpy;
EGLSurface g_surf;

bool egl_init()
{
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, nullptr, nullptr)) {
        fprintf(stderr, "no EGL display\n");
        return false;
    }
    const EGLint cfgAttr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_DEPTH_SIZE, 24, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(g_dpy, cfgAttr, &cfg, 1, &n) || n == 0) {
        fprintf(stderr, "no EGL config\n");
        return false;
    }
    const EGLint pbAttr[] = {EGL_WIDTH, 960, EGL_HEIGHT, 544, EGL_NONE};
    g_surf = eglCreatePbufferSurface(g_dpy, cfg, pbAttr);
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(g_dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(g_dpy, g_surf, g_surf, ctx)) {
        fprintf(stderr, "no GLES 2 context\n");
        return false;
    }
    glViewport(0, 0, 960, 544);
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0)
            g_verbose = true;
        else if (strcmp(argv[i], "--png") == 0 && i + 1 < argc)
            g_ppmDir = argv[++i];
    }
    if (!egl_init())
        return 2;
    printf("GL: %s\n", (const char *)glGetString(GL_RENDERER));
    if (!gsr::gpu::init()) {
        fprintf(stderr, "the renderer's shaders do not build\n");
        return 2;
    }
    pglr_init();
    case_sprite_coverage();
    case_gouraud();
    case_texture();
    case_clut();
    case_blend();
    case_alpha_test();
    case_depth();
    case_fog();
    case_fbmsk_fba();
    case_date();
    case_render_to_texture();
    case_gif();
    case_strip();
    case_present();
    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
