/* gsr_gl.cpp - the Vita renderer's GPU over OpenGL ES 2 (gsr_gpu.h).
 *
 * vitaGL on the PS Vita (its GLSL translator compiles the shaders below with
 * the system's shader compiler, libshacccg), Mesa's GLES 2 on a development
 * host (tools/vita_render_test).  The shaders are GLSL ES 1.00, the subset
 * both read.
 *
 * The GS pixel pipeline is one fragment program built in variants (a key of
 * what it branches on, compiled at first use and kept): the texture function
 * (TEX0 TFX / TCC), fog, the alpha test of the pass, DATE, SCANMSK, FBA, the
 * blend's premultiplication and C, C = Ad by the shader - the PC renderer's
 * ps_body (src/engine/pgl/native/pgl_d3d.cpp) in its GS units, with what
 * the GPU lacks done otherwise:
 *   - no dual-source blending: the blend's C (As / 128, FIX / 128) leaves
 *     in the alpha output as SRC_ALPHA, the frame's alpha written by a pass
 *     of its own (gsr_exec.cpp draw_passes);
 *   - no flat varyings: a flat primitive's vertices carry the kicking
 *     vertex's colour (gsr_exec.cpp);
 *   - no integer texel loads: the destination is read through a copy
 *     (copy_of) at gl_FragCoord. */
#include "engine/pgl/vita/gsr_gpu.h"

#include "platform/fpu.h"
#include "platform/log.h"

#ifdef __vita__
#include <vitaGL.h>
#else
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef GL_DEPTH_COMPONENT24
#define GL_DEPTH_COMPONENT24 0x81A6
#endif

namespace gsr {
namespace gpu {

struct Texture {
    GLuint id = 0;
    int w = 0, h = 0;
    bool linear = false;
    bool repeatU = false, repeatV = false;
};

struct Target {
    Texture tex;
    GLuint fbo = 0;
    GLuint depth = 0;
};

namespace {

using pgl::gs::AlphaGate;
using pgl::gs::BlendFactor;
using pgl::gs::BlendOp;
using pgl::gs::ColorPremul;
using pgl::gs::Compare;

bool g_ready = false;
void (*g_swap)() = nullptr;
uint32_t g_draws = 0, g_tris = 0;
int g_screenW = 960, g_screenH = 544;

/* ---- Shaders --------------------------------------------------------------- */

const char *kVs =
    "attribute vec3 a_pos;\n"
    "attribute vec3 a_stq;\n"
    "attribute vec4 a_col;\n"
    "attribute float a_fog;\n"
    "uniform vec2 u_vp;\n"
    "varying vec3 v_stq;\n"
    "varying vec4 v_col;\n"
    "varying float v_fog;\n"
    "void main() {\n"
    /* the GS samples a pixel at its integer coordinate, GL at its centre:
     * the GS's (x, y) is GL's (x + 0.5, y + 0.5) */
    "    gl_Position = vec4((a_pos.x + 0.5) / u_vp.x * 2.0 - 1.0, (a_pos.y + 0.5) / u_vp.y * 2.0 - 1.0,\n"
    "                       a_pos.z * 2.0 - 1.0, 1.0);\n"
    "    v_stq = a_stq;\n"
    "    v_col = a_col;\n"
    "    v_fog = a_fog;\n"
    "}\n";

/* The GS pixel pipeline (pgl_d3d.cpp ps_body, in GS units: colours and
 * texels as bytes 0..255, 0x80 = 1.0). */
const char *kFsBody =
    "uniform sampler2D u_tex;\n"
    "uniform sampler2D u_dst;\n"
    "uniform vec4 u_texRect;\n"         /* x0, y0, 1 / w, 1 / h */
    "uniform vec2 u_dstSize;\n"
    "uniform float u_aref;\n"
    "uniform float u_fix;\n"
    "uniform vec3 u_fogCol;\n"
    "varying vec3 v_stq;\n"
    "varying vec4 v_col;\n"
    "varying float v_fog;\n"
    "bool test_alpha(float a) {\n"
    "#if ATST == 0\n"
    "    return false;\n"
    "#elif ATST == 1\n"
    "    return true;\n"
    "#elif ATST == 2\n"
    "    return a < u_aref;\n"
    "#elif ATST == 3\n"
    "    return a <= u_aref;\n"
    "#elif ATST == 4\n"
    "    return a == u_aref;\n"
    "#elif ATST == 5\n"
    "    return a >= u_aref;\n"
    "#elif ATST == 6\n"
    "    return a > u_aref;\n"
    "#else\n"
    "    return a != u_aref;\n"
    "#endif\n"
    "}\n"
    "void main() {\n"
    "#if SCAN >= 2\n"
    "    float row = floor(gl_FragCoord.y);\n"
    "    if (mod(row, 2.0) == float(SCAN - 2)) discard;\n"
    "#endif\n"
    "#if DATE || BLENDAD\n"
    "    vec4 d = floor(texture2D(u_dst, gl_FragCoord.xy / u_dstSize) * 255.0 + 0.5);\n"
    "#endif\n"
    "#if DATE\n"
    "    if ((d.a >= 128.0) != (DATM == 1)) discard;\n"
    "#endif\n"
    "    vec4 c = floor(v_col + 0.001);\n"
    "#if TME\n"
    "    vec2 uv = (v_stq.xy / v_stq.z - u_texRect.xy) * u_texRect.zw;\n"
    "#if WRAPU\n"
    "    uv.x = fract(uv.x);\n"
    "#endif\n"
    "#if WRAPV\n"
    "    uv.y = fract(uv.y);\n"
    "#endif\n"
    "    vec4 t = floor(texture2D(u_tex, uv) * 255.0 + 0.5);\n"
    "    vec3 rgb;\n"
    "    float a;\n"
    "#if TFX == 1\n"
    "    rgb = t.rgb;\n"
    "#elif FULLCOLOR\n"
    "    rgb = floor(t.rgb * c.rgb / 255.0 + 0.5);\n"
    "#else\n"
    "    rgb = floor(t.rgb * c.rgb / 128.0);\n"
    "#endif\n"
    "#if TFX >= 2\n"
    "    rgb += c.a;\n"
    "#endif\n"
    "#if !TCC\n"
    "    a = c.a;\n"
    "#elif TFX == 0\n"
    "    a = floor(t.a * c.a / 128.0);\n"
    "#elif TFX == 2\n"
    "    a = t.a + c.a;\n"
    "#else\n"
    "    a = t.a;\n"
    "#endif\n"
    "    c = min(vec4(rgb, a), 255.0);\n"
    "#endif\n"
    "#if FGE\n"
    "    float f = clamp(floor(v_fog), 0.0, 255.0);\n"
    "    c.rgb = floor((f * c.rgb + (255.0 - f) * u_fogCol) / 255.0);\n"
    "#endif\n"
    "    c = clamp(c, 0.0, 255.0);\n"
    "#if GATE == 1\n"
    "    if (!test_alpha(c.a)) discard;\n"
    "#elif GATE == 2\n"
    "    if (test_alpha(c.a)) discard;\n"
    "#endif\n"
    "#if CFIX\n"
    "    float cf = u_fix / 128.0;\n"
    "#else\n"
    "    float cf = c.a / 128.0;\n"
    "#endif\n"
    "    float aOut = c.a;\n"
    "#if FBA\n"
    "    if (aOut < 128.0) aOut += 128.0;\n"
    "#endif\n"
    "    vec3 rgbOut = c.rgb / 255.0;\n"
    "#if PREMUL == 1\n"
    "    rgbOut = clamp(c.rgb * (1.0 + min(cf, 1.0)) / 255.0, 0.0, 1.0);\n"
    "#elif PREMUL == 2\n"
    "    rgbOut = clamp(c.rgb / 128.0, 0.0, 1.0);\n"
    "#elif PREMUL == 3\n"
    "    rgbOut = vec3(min(cf, 1.0));\n"
    "#elif PREMUL == 4\n"
    "    rgbOut = vec3(0.0);\n"
    "#elif PREMUL == 5\n"
    "    rgbOut = min(floor(c.rgb * cf), 255.0) / 255.0;\n"
    "#endif\n"
    "#if BLENDAD\n"
    /* C = Ad (AdMode::Shader): ((A - B) Ad >> 7) + D, clamped */
    "    vec3 A = SEL_A == 0 ? c.rgb : (SEL_A == 1 ? d.rgb : vec3(0.0));\n"
    "    vec3 B = SEL_B == 0 ? c.rgb : (SEL_B == 1 ? d.rgb : vec3(0.0));\n"
    "    vec3 D = SEL_D == 0 ? c.rgb : (SEL_D == 1 ? d.rgb : vec3(0.0));\n"
    "    rgbOut = clamp(floor((A - B) * d.a / 128.0) + D, 0.0, 255.0) / 255.0;\n"
    "#endif\n"
    "#if ALPHAC\n"
    "    gl_FragColor = vec4(rgbOut, clamp(cf, 0.0, 1.0));\n"
    "#else\n"
    "    gl_FragColor = vec4(rgbOut, aOut / 255.0);\n"
    "#endif\n"
    "}\n";

/* Full-screen copies (the grow, the presentation, the half blend, the
 * colour correction) */
const char *kVsQuad =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "    v_uv = a_uv;\n"
    "}\n";
const char *kFsCopy =
    "uniform sampler2D u_tex;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_uv); }\n";
const char *kFsOpaque =
    "uniform sampler2D u_tex;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(u_tex, v_uv).rgb, 1.0); }\n";
/* (t + before) / 2, per byte as the GS's field average (rounded down) */
const char *kFsHalf =
    "uniform sampler2D u_tex;\n"
    "uniform sampler2D u_dst;\n"
    "uniform vec2 u_dstSize;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    vec4 a = floor(texture2D(u_tex, v_uv) * 255.0 + 0.5);\n"
    "    vec4 b = floor(texture2D(u_dst, gl_FragCoord.xy / u_dstSize) * 255.0 + 0.5);\n"
    "    gl_FragColor = floor((a + b) * 0.5) / 255.0;\n"
    "}\n";
/* pfx_color_correction (pgl_d3d.cpp ps_pfx_color): the curve, then the
 * matrix as three clamped sprite passes */
const char *kFsPfx =
    "uniform sampler2D u_tex;\n"
    "uniform sampler2D u_curve;\n"
    "uniform vec3 u_colR;\n"
    "uniform vec3 u_colG;\n"
    "uniform vec3 u_colB;\n"
    "varying vec2 v_uv;\n"
    "vec3 curve(float i) { return floor(texture2D(u_curve, vec2((i + 0.5) / 256.0, 0.5)).rgb * 255.0 + 0.5); }\n"
    "void main() {\n"
    "    vec3 s = floor(texture2D(u_tex, v_uv).rgb * 255.0 + 0.5);\n"
    "    vec3 p1 = min(floor(curve(s.r) * u_colR / 128.0), 255.0);\n"
    "    vec3 p2 = min(p1 + floor(curve(s.b) * u_colB / 128.0), 255.0);\n"
    "    vec3 p3 = min(p2 + floor(curve(s.g) * u_colG / 128.0), 255.0);\n"
    "    gl_FragColor = vec4(p3 / 255.0, 0.0);\n"
    "}\n";

struct Program {
    GLuint id = 0;
    GLint vp = -1, texRect = -1, dstSize = -1, aref = -1, fix = -1, fogCol = -1;
    GLint tex = -1, dst = -1, curve = -1, colR = -1, colG = -1, colB = -1;
};

GLuint compile(GLenum type, const std::string &src, const char *name)
{
    GLuint s = glCreateShader(type);
    const char *p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        pclog::write("gsr: the shader %s does not compile: %s", name, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool link(Program &p, const std::string &vs, const std::string &fs, const char *name, bool quad)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs, name);
    GLuint f = compile(GL_FRAGMENT_SHADER, fs, name);
    if (v == 0 || f == 0)
        return false;
    p.id = glCreateProgram();
    glAttachShader(p.id, v);
    glAttachShader(p.id, f);
    if (quad) {
        glBindAttribLocation(p.id, 0, "a_pos");
        glBindAttribLocation(p.id, 1, "a_uv");
    } else {
        glBindAttribLocation(p.id, 0, "a_pos");
        glBindAttribLocation(p.id, 1, "a_stq");
        glBindAttribLocation(p.id, 2, "a_col");
        glBindAttribLocation(p.id, 3, "a_fog");
    }
    glLinkProgram(p.id);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        glGetProgramInfoLog(p.id, sizeof(log), nullptr, log);
        pclog::write("gsr: the program %s does not link: %s", name, log);
        glDeleteProgram(p.id);
        p.id = 0;
        return false;
    }
    p.vp = glGetUniformLocation(p.id, "u_vp");
    p.texRect = glGetUniformLocation(p.id, "u_texRect");
    p.dstSize = glGetUniformLocation(p.id, "u_dstSize");
    p.aref = glGetUniformLocation(p.id, "u_aref");
    p.fix = glGetUniformLocation(p.id, "u_fix");
    p.fogCol = glGetUniformLocation(p.id, "u_fogCol");
    p.tex = glGetUniformLocation(p.id, "u_tex");
    p.dst = glGetUniformLocation(p.id, "u_dst");
    p.curve = glGetUniformLocation(p.id, "u_curve");
    p.colR = glGetUniformLocation(p.id, "u_colR");
    p.colG = glGetUniformLocation(p.id, "u_colG");
    p.colB = glGetUniformLocation(p.id, "u_colB");
    glUseProgram(p.id);
    if (p.tex >= 0)
        glUniform1i(p.tex, 0);
    if (p.dst >= 0)
        glUniform1i(p.dst, 1);
    if (p.curve >= 0)
        glUniform1i(p.curve, 1);
    return true;
}

const char *kPrecision = "precision highp float;\n";

/* The GS pipeline's variant key: what the fragment program branches on. */
uint32_t variant_key(const DrawParams &p, bool wrapU, bool wrapV)
{
    uint32_t k = 0;
    k |= p.tme ? 1u : 0u;
    k |= (uint32_t)(p.tme ? p.tfx & 3 : 0) << 1;
    k |= (p.tme && p.tcc) ? 1u << 3 : 0u;
    k |= p.fog ? 1u << 4 : 0u;
    k |= (p.tme && p.fullColor) ? 1u << 5 : 0u;
    const uint32_t gate = (uint32_t)p.gate;
    k |= gate << 6;
    k |= (gate != 0 ? (uint32_t)p.alphaFunc & 7 : 0u) << 8;
    k |= p.fba ? 1u << 11 : 0u;
    k |= p.date ? 1u << 12 : 0u;
    k |= (p.date && p.datm) ? 1u << 13 : 0u;
    k |= (uint32_t)(p.scanmask >= 2 ? p.scanmask & 3 : 0) << 14;
    k |= ((uint32_t)p.premul & 7) << 16;
    k |= p.cFix ? 1u << 19 : 0u;
    k |= p.alphaIsC ? 1u << 20 : 0u;
    k |= p.blendAd ? 1u << 21 : 0u;
    k |= (p.blendAd ? (uint32_t)p.adSel : 0u) << 22;
    k |= (p.tme && wrapU) ? 1u << 30 : 0u;
    k |= (p.tme && wrapV) ? 1u << 31 : 0u;
    return k;
}

std::string variant_source(uint32_t k)
{
    char defs[512];
    snprintf(defs, sizeof(defs),
             "#define TME %u\n#define TFX %u\n#define TCC %u\n#define FGE %u\n#define FULLCOLOR %u\n"
             "#define GATE %u\n#define ATST %u\n#define FBA %u\n#define DATE %u\n#define DATM %u\n"
             "#define SCAN %u\n#define PREMUL %u\n#define CFIX %u\n#define ALPHAC %u\n#define BLENDAD %u\n"
             "#define SEL_A %u\n#define SEL_B %u\n#define SEL_D %u\n#define WRAPU %u\n#define WRAPV %u\n",
             k & 1, (k >> 1) & 3, (k >> 3) & 1, (k >> 4) & 1, (k >> 5) & 1, (k >> 6) & 3, (k >> 8) & 7,
             (k >> 11) & 1, (k >> 12) & 1, (k >> 13) & 1, (k >> 14) & 3, (k >> 16) & 7, (k >> 19) & 1,
             (k >> 20) & 1, (k >> 21) & 1, (k >> 22) & 3, (k >> 24) & 3, (k >> 28) & 3, (k >> 30) & 1,
             (k >> 31) & 1);
    return std::string(kPrecision) + defs + kFsBody;
}

std::unordered_map<uint32_t, Program> g_variants;
Program g_copy, g_opaque, g_half, g_pfx;
Texture g_white;            /* (a texture unit never left unbound) */
Texture g_curve;            /* the colour correction's 256 x 1 curve */

const Program *variant(uint32_t k)
{
    auto it = g_variants.find(k);
    if (it != g_variants.end())
        return it->second.id != 0 ? &it->second : nullptr;
    Program &p = g_variants[k];
    char name[32];
    snprintf(name, sizeof(name), "gs-%08X", k);
    link(p, std::string(kPrecision) + kVs, variant_source(k), name, false);
    return p.id != 0 ? &p : nullptr;
}

/* ---- GL state -------------------------------------------------------------- */

GLuint g_boundFbo = ~0u;

void bind_fbo(GLuint fbo, int w, int h)
{
    if (g_boundFbo != fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        g_boundFbo = fbo;
    }
    glViewport(0, 0, w, h);
}

void tex_params(Texture &t, bool linear, bool repeatU, bool repeatV)
{
    glBindTexture(GL_TEXTURE_2D, t.id);
    if (t.linear != linear) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
        t.linear = linear;
    }
    if (t.repeatU != repeatU) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeatU ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        t.repeatU = repeatU;
    }
    if (t.repeatV != repeatV) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeatV ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        t.repeatV = repeatV;
    }
}

void make_texture(Texture &t, int w, int h, const void *pixels)
{
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    t.w = w;
    t.h = h;
    t.linear = t.repeatU = t.repeatV = false;
}

bool pot(int v) { return v > 0 && (v & (v - 1)) == 0; }

GLenum gl_factor(BlendFactor f)
{
    switch (f) {
    case BlendFactor::Zero: return GL_ZERO;
    case BlendFactor::One: return GL_ONE;
    case BlendFactor::SrcC: return GL_SRC_ALPHA;
    case BlendFactor::InvSrcC: return GL_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::DstAlpha: return GL_DST_ALPHA;
    case BlendFactor::InvDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
    case BlendFactor::DstColor: return GL_DST_COLOR;
    }
    return GL_ONE;
}

GLenum gl_compare(Compare c)
{
    switch (c) {
    case Compare::Never: return GL_NEVER;
    case Compare::Always: return GL_ALWAYS;
    case Compare::Less: return GL_LESS;
    case Compare::LessEqual: return GL_LEQUAL;
    case Compare::Equal: return GL_EQUAL;
    case Compare::GreaterEqual: return GL_GEQUAL;
    case Compare::Greater: return GL_GREATER;
    case Compare::NotEqual: return GL_NOTEQUAL;
    }
    return GL_ALWAYS;
}

/* The scratch copy of copy_of, kept at the size asked last. */
Texture g_scratch;

/* A quad of the rectangle (x0, y0) - (x1, y1) in NDC with uv (u0, v0) - (u1, v1). */
void draw_quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
    const float pos[8] = {x0, y0, x1, y0, x0, y1, x1, y1};
    const float uv[8] = {u0, v0, u1, v0, u0, v1, u1, v1};
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uv);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void plain_state()
{
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

} // namespace

/* ======================================================================== */

bool init()
{
    if (g_ready)
        return true;
    fpu::DefaultFpuMode fpuMode;
    const std::string pre = kPrecision;
    if (!link(g_copy, pre + kVsQuad, pre + kFsCopy, "copy", true) ||
        !link(g_opaque, pre + kVsQuad, pre + kFsOpaque, "present", true) ||
        !link(g_half, pre + kVsQuad, pre + kFsHalf, "half", true) ||
        !link(g_pfx, pre + kVsQuad, pre + kFsPfx, "pfx", true))
        return false;
    /* the common variant first: a shader that does not build is said now */
    DrawParams p;
    if (variant(variant_key(p, false, false)) == nullptr)
        return false;
    const uint32_t white = 0xFFFFFFFFu;
    make_texture(g_white, 1, 1, &white);
    make_texture(g_curve, 256, 1, nullptr);
#ifdef GL_DITHER
    glDisable(GL_DITHER);                   /* (vitaGL: GXM has no dither state) */
#endif
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    GLint vp[4] = {0, 0, 960, 544};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] > 0 && vp[3] > 0) {
        g_screenW = vp[2];
        g_screenH = vp[3];
    }
    g_ready = true;
    pclog::write("gsr: the GPU is up (%s; screen %d x %d)", (const char *)glGetString(GL_RENDERER),
                 g_screenW, g_screenH);
    return true;
}

bool ready() { return g_ready; }
void set_swap(void (*swap)()) { g_swap = swap; }

void stats(uint32_t *draws, uint32_t *triangles)
{
    *draws = g_draws;
    *triangles = g_tris;
    g_draws = g_tris = 0;
}

void screen_size(int *w, int *h)
{
    *w = g_screenW;
    *h = g_screenH;
}

/* ---- Textures -------------------------------------------------------------- */

Texture *texture_create(int w, int h, const uint32_t *pixels)
{
    fpu::DefaultFpuMode fpuMode;
    Texture *t = new Texture;
    make_texture(*t, w, h, pixels);
    return t;
}

void texture_update(Texture *t, int x, int y, int w, int h, const uint32_t *pixels)
{
    if (t == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

void texture_destroy(Texture *t)
{
    if (t == nullptr)
        return;
    fpu::DefaultFpuMode fpuMode;
    glDeleteTextures(1, &t->id);
    delete t;
}

int texture_width(const Texture *t) { return t != nullptr ? t->w : 0; }
int texture_height(const Texture *t) { return t != nullptr ? t->h : 0; }

/* ---- Targets --------------------------------------------------------------- */

Target *target_create(int w, int h)
{
    fpu::DefaultFpuMode fpuMode;
    Target *t = new Target;
    make_texture(t->tex, w, h, nullptr);
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    g_boundFbo = t->fbo;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex.id, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        pclog::write("gsr: a %d x %d target is not complete", w, h);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    return t;
}

void target_destroy(Target *t)
{
    if (t == nullptr)
        return;
    fpu::DefaultFpuMode fpuMode;
    if (g_boundFbo == t->fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFbo = 0;
    }
    glDeleteFramebuffers(1, &t->fbo);
    if (t->depth != 0)
        glDeleteRenderbuffers(1, &t->depth);
    glDeleteTextures(1, &t->tex.id);
    delete t;
}

Texture *target_texture(Target *t) { return t != nullptr ? &t->tex : nullptr; }
int target_width(const Target *t) { return t != nullptr ? t->tex.w : 0; }
int target_height(const Target *t) { return t != nullptr ? t->tex.h : 0; }
bool target_has_depth(const Target *t) { return t != nullptr && t->depth != 0; }

void target_attach_depth(Target *t)
{
    if (t == nullptr || t->depth != 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    glGenRenderbuffers(1, &t->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, t->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, t->tex.w, t->tex.h);
    if (glGetError() != GL_NO_ERROR)        /* (a GLES 2 without 24-bit depth) */
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, t->tex.w, t->tex.h);
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, t->depth);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearDepthf(0.0f);
    glClear(GL_DEPTH_BUFFER_BIT);
}

void target_copy(Target *from, int sx, int sy, int sw, int sh, Target *to, int dx, int dy, int dw, int dh)
{
    if (from == nullptr || to == nullptr || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    Texture *src = &from->tex;
    if (from == to)
        src = copy_of(from);
    bind_fbo(to->fbo, to->tex.w, to->tex.h);
    plain_state();
    glUseProgram(g_copy.id);
    glActiveTexture(GL_TEXTURE0);
    tex_params(*src, false, false, false);
    const float W = (float)to->tex.w, H = (float)to->tex.h, sW = (float)src->w, sH = (float)src->h;
    draw_quad(dx / W * 2 - 1, dy / H * 2 - 1, (dx + dw) / W * 2 - 1, (dy + dh) / H * 2 - 1,
              sx / sW, sy / sH, (sx + sw) / sW, (sy + sh) / sH);
}

Texture *copy_of(Target *t)
{
    if (t == nullptr)
        return nullptr;
    fpu::DefaultFpuMode fpuMode;
    if (g_scratch.id == 0 || g_scratch.w != t->tex.w || g_scratch.h != t->tex.h) {
        if (g_scratch.id != 0)
            glDeleteTextures(1, &g_scratch.id);
        make_texture(g_scratch, t->tex.w, t->tex.h, nullptr);
    }
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_scratch.id);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, t->tex.w, t->tex.h);
    return &g_scratch;
}

void target_read(Target *t, int x, int y, int w, int h, uint32_t *out)
{
    if (t == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

void target_write(Target *t, int x, int y, int w, int h, const uint32_t *pixels)
{
    if (t == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t->tex.id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

void target_fill(Target *t, int x, int y, int w, int h, uint32_t rgba, uint8_t mask, float depth)
{
    if (t == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, w, h);
    GLbitfield bits = 0;
    if (mask != 0) {
        glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
        glClearColor((rgba & 0xFF) / 255.0f, ((rgba >> 8) & 0xFF) / 255.0f, ((rgba >> 16) & 0xFF) / 255.0f,
                     (rgba >> 24) / 255.0f);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if (depth >= 0.0f && t->depth != 0) {
        glDepthMask(GL_TRUE);
        glClearDepthf(depth);
        bits |= GL_DEPTH_BUFFER_BIT;
    }
    if (bits != 0)
        glClear(bits);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

/* ---- Draws ----------------------------------------------------------------- */

void draw(Target *t, const DrawParams &p, const Sampler &s, const Vertex *v, int n)
{
    if (t == nullptr || n < 3)
        return;
    fpu::DefaultFpuMode fpuMode;
    Texture *tex = p.tme ? s.tex : nullptr;
    if (p.tme && tex == nullptr)
        tex = &g_white;
    /* (a texture that is not a power of two repeats in the shader: GLES 2
     * repeats only those) */
    const bool potTex = tex != nullptr && pot(tex->w) && pot(tex->h);
    const bool wrapU = p.tme && s.repeatU && !potTex;
    const bool wrapV = p.tme && s.repeatV && !potTex;
    const Program *prog = variant(variant_key(p, wrapU, wrapV));
    if (prog == nullptr)
        return;
    /* the destination's copy first (DATE, C = Ad): it binds the target's
     * framebuffer to read it */
    Texture *dst = (p.date || p.blendAd) ? copy_of(t) : nullptr;
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    glUseProgram(prog->id);
    glUniform2f(prog->vp, (float)t->tex.w, (float)t->tex.h);
    if (prog->texRect >= 0)
        glUniform4f(prog->texRect, s.x0, s.y0, s.w != 0 ? 1.0f / s.w : 0.0f, s.h != 0 ? 1.0f / s.h : 0.0f);
    if (prog->dstSize >= 0)
        glUniform2f(prog->dstSize, (float)t->tex.w, (float)t->tex.h);
    if (prog->aref >= 0)
        glUniform1f(prog->aref, (float)p.aref);
    if (prog->fix >= 0)
        glUniform1f(prog->fix, (float)p.fix);
    if (prog->fogCol >= 0)
        glUniform3f(prog->fogCol, (float)p.fogR, (float)p.fogG, (float)p.fogB);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, dst != nullptr ? dst->id : g_white.id);
    glActiveTexture(GL_TEXTURE0);
    if (tex != nullptr)
        tex_params(*tex, s.linear, s.repeatU && potTex, s.repeatV && potTex);
    else
        glBindTexture(GL_TEXTURE_2D, g_white.id);

    /* blend */
    if (p.blend) {
        glEnable(GL_BLEND);
        const GLenum eq = p.op == BlendOp::Add ? GL_FUNC_ADD
                        : p.op == BlendOp::Subtract ? GL_FUNC_SUBTRACT : GL_FUNC_REVERSE_SUBTRACT;
        glBlendEquationSeparate(eq, GL_FUNC_ADD);
        glBlendFuncSeparate(gl_factor(p.src), gl_factor(p.dst), GL_ONE, GL_ZERO);
    } else {
        glDisable(GL_BLEND);
    }
    glColorMask((p.writeMask & 1) != 0, (p.writeMask & 2) != 0, (p.writeMask & 4) != 0, (p.writeMask & 8) != 0);
    /* depth */
    if (p.depthTest && t->depth != 0) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(gl_compare(p.depthFunc));
        glDepthMask(p.depthWrite ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_CULL_FACE);
    /* the scissor (inclusive; the target's own edge beyond) */
    const int x0 = p.sx0 > 0 ? p.sx0 : 0, y0 = p.sy0 > 0 ? p.sy0 : 0;
    const int x1 = p.sx1 < t->tex.w - 1 ? p.sx1 : t->tex.w - 1, y1 = p.sy1 < t->tex.h - 1 ? p.sy1 : t->tex.h - 1;
    if (x1 < x0 || y1 < y0)
        return;
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, y0, x1 - x0 + 1, y1 - y0 + 1);

    const GLsizei stride = sizeof(Vertex);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, &v[0].x);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, &v[0].s);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, stride, &v[0].rgba);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride, &v[0].fog);
    glDrawArrays(GL_TRIANGLES, 0, n - n % 3);
    g_draws++;
    g_tris += (uint32_t)(n / 3);
}

/* ---- Effects --------------------------------------------------------------- */

void pfx_color(Target *src, Target *dst, int w, int h, const uint8_t *curve, uint32_t colR, uint32_t colG,
               uint32_t colB)
{
    if (src == nullptr || dst == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    uint32_t c[256];
    for (int i = 0; i < 256; i++)
        c[i] = (uint32_t)curve[3 * i] | (uint32_t)curve[3 * i + 1] << 8 | (uint32_t)curve[3 * i + 2] << 16 |
               0xFF000000u;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, g_curve.id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    Texture *s = src == dst ? copy_of(src) : &src->tex;
    glActiveTexture(GL_TEXTURE0);
    tex_params(*s, false, false, false);
    bind_fbo(dst->fbo, dst->tex.w, dst->tex.h);
    plain_state();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);   /* (alpha kept) */
    glUseProgram(g_pfx.id);
    auto col = [](GLint loc, uint32_t v) {
        glUniform3f(loc, (float)(v & 0xFF), (float)((v >> 8) & 0xFF), (float)((v >> 16) & 0xFF));
    };
    col(g_pfx.colR, colR);
    col(g_pfx.colG, colG);
    col(g_pfx.colB, colB);
    const float W = (float)dst->tex.w, H = (float)dst->tex.h;
    draw_quad(-1, -1, w / W * 2 - 1, h / H * 2 - 1, 0, 0, (float)w / s->w, (float)h / s->h);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
}

void half_blend(Target *t, Texture *before, int w, int h)
{
    if (t == nullptr || before == nullptr || w <= 0 || h <= 0)
        return;
    fpu::DefaultFpuMode fpuMode;
    Texture *now = copy_of(t);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, now->id);
    glActiveTexture(GL_TEXTURE0);
    tex_params(*before, false, false, false);
    bind_fbo(t->fbo, t->tex.w, t->tex.h);
    plain_state();
    glUseProgram(g_half.id);
    glUniform2f(g_half.dstSize, (float)t->tex.w, (float)t->tex.h);
    const float W = (float)t->tex.w, H = (float)t->tex.h;
    draw_quad(-1, -1, w / W * 2 - 1, h / H * 2 - 1, 0, 0, w / (float)before->w, h / (float)before->h);
}

/* ---- The screen ------------------------------------------------------------ */

void present(Target *t, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh)
{
    fpu::DefaultFpuMode fpuMode;
    bind_fbo(0, g_screenW, g_screenH);
    plain_state();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (t != nullptr && sw > 0 && sh > 0 && dw > 0 && dh > 0) {
        glUseProgram(g_opaque.id);
        glActiveTexture(GL_TEXTURE0);
        tex_params(t->tex, true, false, false);
        const float W = (float)g_screenW, H = (float)g_screenH;
        /* the GS's row 0 at the top of the screen (GL's y up) */
        const float x0 = dx / W * 2 - 1, x1 = (dx + dw) / W * 2 - 1;
        const float y0 = 1 - dy / H * 2, y1 = 1 - (dy + dh) / H * 2;
        const float tw = (float)t->tex.w, th = (float)t->tex.h;
        draw_quad(x0, y0, x1, y1, sx / tw, sy / th, (sx + sw) / tw, (sy + sh) / th);
    }
    if (g_swap != nullptr)
        g_swap();
}

void present_black()
{
    present(nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
}

} /* namespace gpu */
} /* namespace gsr */
