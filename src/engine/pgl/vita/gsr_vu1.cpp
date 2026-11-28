/* gsr_vu1.cpp - the VU1 programs of the Vita renderer, in software (gsr.h).
 *
 * The PS2's VU1 transformed, lit, clipped and projected the models' vertices
 * and sent the GS screen vertices; so does this, on the CPU, into the GS of
 * gsr_exec.cpp.  It is the PC renderer's vertex and geometry shaders
 * (src/engine/pgl/native/pgl_d3d.cpp vs_vu1, gs_vu1, project_vu1; their
 * constants from pgl_exec.cpp submit_vu1 and vu1_depth) in C++: the same
 * lighting programs, the same clipper (the microcode's Sutherland-Hodgman
 * over the guard band and z), the same depth from w, the same culling.  The
 * Vita's GPU has no geometry stage, and the GS wants screen vertices: the
 * PS2's own division of the work.
 *
 * Phase 2's form: every vertex on one CPU core.  (A batch inside the
 * clipper's planes could be transformed and lit on the GPU instead, as the
 * PC's vs_vu1_direct does: docs/vita.md "Renderer".) */
#include "engine/pgl/vita/gsr.h"

#include "engine/pgl/native/vif_model.h"
#include "platform/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace gsr {

uint32_t vram_read32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);

namespace {

enum Program { P_DEFAULT = 0, P_DIFFUSE, P_SPEC2, P_SPEC4, P_LOCAL, P_ENVMTX, P_ENVMAP, P_CONST, P_FLARE };

/* The lighting program of the microcode address the EE chose
 * (pgl_exec.cpp light_program). */
bool light_program(uint32_t prog, int &program, int &e)
{
    e = 16;
    switch (prog) {
    case 0x04E: program = P_DEFAULT; return true;
    case 0x057: program = P_SPEC2; e = 4; return true;
    case 0x082: program = P_SPEC2; e = 8; return true;
    case 0x0AF: program = P_SPEC2; return true;
    case 0x0DE: program = P_SPEC4; e = 4; return true;
    case 0x115: program = P_SPEC4; e = 8; return true;
    case 0x14C: program = P_SPEC4; return true;
    case 0x185: program = P_DIFFUSE; return true;
    case 0x1AD: program = P_LOCAL; e = 4; return true;
    case 0x1E1: program = P_LOCAL; e = 8; return true;
    case 0x21A: program = P_LOCAL; return true;
    case 0x257: program = P_ENVMTX; return true;
    case 0x297: program = P_ENVMAP; return true;
    case 0x2DB: program = P_CONST; return true;
    case 0x2F7: program = P_FLARE; return true;
    default: program = P_DEFAULT; return false;
    }
}

struct V4 {
    float x, y, z, w;
};
inline V4 v4(const float *p) { return {p[0], p[1], p[2], p[3]}; }
inline V4 operator+(V4 a, V4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
inline V4 operator*(V4 a, float s) { return {a.x * s, a.y * s, a.z * s, a.w * s}; }
inline V4 vmax0(V4 a) { return {std::max(a.x, 0.0f), std::max(a.y, 0.0f), std::max(a.z, 0.0f), std::max(a.w, 0.0f)}; }
inline V4 vclamp(V4 a, V4 hi)
{
    return {std::min(std::max(a.x, 0.0f), hi.x), std::min(std::max(a.y, 0.0f), hi.y),
            std::min(std::max(a.z, 0.0f), hi.z), std::min(std::max(a.w, 0.0f), hi.w)};
}
inline float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

float pow_e(float x, int e)
{
    const float x2 = x * x, x4 = x2 * x2;
    if (e <= 4)
        return x4;
    const float x8 = x4 * x4;
    if (e <= 8)
        return x8;
    return x8 * x8;
}

/* A lit vertex in the VU1's clip space, before the projection. */
struct Clip {
    float pc[4];
    float st[2];
    float col[4];
    float hide;
};

/* What a draw's vertices share (the constants of vs_vu1 / project_vu1). */
struct Draw {
    const PglrVu1 *vu = nullptr;
    const float (*L)[4] = nullptr;
    int program = P_DEFAULT, e = 16;
    int format = 0;
    float morph = 0;
    float flareOcc = 0;
    float texW = 1, texH = 1;
    /* the depth from w (vu1_depth): mode, A, B */
    int zMode = 0;
    float zA = 0, zB = 0;
    float zNorm = 1;
    float ofx = 0, ofy = 0;
    int cull = 0;               /* 1: cross > 0 dropped, 2: cross < 0 */
    bool flat = false;
    float hideC[3] = {0, 0, 0}, hideH[3] = {0, 0, 0};
    bool hide = false;
};

inline V4 LB(const Draw &d, int k) { return v4(d.L[k]); }

/* vs_vu1: one vertex lit and transformed. */
Clip vertex(const Draw &d, const gt3vif::Vertex &in)
{
    float P[3], N[3], ST[2];
    V4 c = {(float)in.rgba[0], (float)in.rgba[1], (float)in.rgba[2], (float)in.rgba[3]};
    memcpy(P, in.pos, 12);
    memcpy(N, in.nrm, 12);
    memcpy(ST, in.st, 8);
    if (d.format == 1 || d.format == 2) {
        const float m = d.morph;
        for (int k = 0; k < 3; k++) {
            P[k] = in.pos[k] + (in.pos2[k] - in.pos[k]) * m;
            N[k] = in.nrm[k] + (in.nrm2[k] - in.nrm[k]) * m;
        }
        for (int k = 0; k < 2; k++)
            ST[k] = in.st[k] + (in.st2[k] - in.st[k]) * m;
        if (d.format == 1) {
            float cc[4];
            for (int k = 0; k < 4; k++)
                cc[k] = std::trunc((float)in.rgba[k] + ((float)in.rgba2[k] - (float)in.rgba[k]) * m);
            c = v4(cc);
        }
    }
    Clip o;
    o.hide = 0.0f;
    if (d.hide && std::fabs(P[0] - d.hideC[0]) <= d.hideH[0] && std::fabs(P[1] - d.hideC[1]) <= d.hideH[1] &&
        std::fabs(P[2] - d.hideC[2]) <= d.hideH[2])
        o.hide = 1.0f;
    switch (d.program) {
    case P_DIFFUSE: {
        const V4 dd = vmax0(LB(d, 0) * N[0] + LB(d, 1) * N[1] + LB(d, 2) * N[2]);
        c = vclamp(LB(d, 3) + LB(d, 4) * dd.x + LB(d, 5) * dd.y + LB(d, 6) * dd.z + LB(d, 7) * dd.w, LB(d, 8));
        break;
    }
    case P_SPEC2: {
        const V4 t = vmax0(LB(d, 0) * N[0] + LB(d, 1) * N[1] + LB(d, 2) * N[2]);
        c = vclamp(LB(d, 3) + LB(d, 4) * t.x + LB(d, 5) * t.y + LB(d, 6) * pow_e(t.z, d.e) +
                       LB(d, 7) * pow_e(t.w, d.e),
                   LB(d, 8));
        break;
    }
    case P_SPEC4: {
        const V4 dl = vmax0(LB(d, 0) * N[0] + LB(d, 1) * N[1] + LB(d, 2) * N[2]);
        V4 dh = vmax0(LB(d, 8) * N[0] + LB(d, 9) * N[1] + LB(d, 10) * N[2]);
        dh = {pow_e(dh.x, d.e), pow_e(dh.y, d.e), pow_e(dh.z, d.e), pow_e(dh.w, d.e)};
        c = vclamp(LB(d, 3) + LB(d, 4) * dl.x + LB(d, 5) * dl.y + LB(d, 6) * dl.z + LB(d, 7) * dl.w +
                       LB(d, 11) * dh.x + LB(d, 12) * dh.y + LB(d, 13) * dh.z + LB(d, 14) * dh.w,
                   LB(d, 15));
        break;
    }
    case P_LOCAL: {
        const V4 L0 = LB(d, 0), L1 = LB(d, 1), L2 = LB(d, 2), L3 = LB(d, 3), L4 = LB(d, 4);
        const float V[3] = {P[0] - L3.x, P[1] - L3.y, P[2] - L3.z};
        const float vn = dot3(V, N);
        const float R[3] = {V[0] - 2 * vn * N[0], V[1] - 2 * vn * N[1], V[2] - 2 * vn * N[2]};
        const float lx[3] = {L0.x, L1.x, L2.x};
        const float r = std::max(dot3(lx, R) / std::sqrt(std::max(dot3(V, V), 1e-30f)), 0.0f);
        const float p = pow_e(r, d.e);
        c = {std::trunc(L4.x * p), std::trunc(L4.y * p), std::trunc(L4.z * p), 128.0f};
        break;
    }
    case P_ENVMTX: {
        const V4 L0 = LB(d, 0), L1 = LB(d, 1), L2 = LB(d, 2), L3 = LB(d, 3), L4 = LB(d, 4), L5 = LB(d, 5);
        const float V[3] = {P[0] - L3.x, P[1] - L3.y, P[2] - L3.z};
        const float iv = 1.0f / std::sqrt(std::max(dot3(V, V), 1e-30f));
        const float vn = dot3(V, N);
        const float R[3] = {(V[0] - 2 * vn * N[0]) * iv, (V[1] - 2 * vn * N[1]) * iv, (V[2] - 2 * vn * N[2]) * iv};
        const float Rv[3] = {R[0] * L0.x + R[1] * L1.x + R[2] * L2.x, R[0] * L0.y + R[1] * L1.y + R[2] * L2.y,
                             R[0] * L0.z + R[1] * L1.z + R[2] * L2.z};
        const float m = 0.5f / std::sqrt(std::max(Rv[0] * Rv[0] + Rv[1] * Rv[1] + (Rv[2] + 1) * (Rv[2] + 1), 1e-30f));
        ST[0] = 0.5f + Rv[0] * m;
        ST[1] = 0.5f - Rv[1] * m;
        const V4 k = L4 + L5 * std::min(vn * iv, 0.0f);
        c = {std::trunc(c.x * k.x), std::trunc(c.y * k.y), std::trunc(c.z * k.z), std::trunc(c.w * k.w)};
        break;
    }
    case P_ENVMAP: {
        const V4 L0 = LB(d, 0), L1 = LB(d, 1), L2 = LB(d, 2), L3 = LB(d, 3), L4 = LB(d, 4), L5 = LB(d, 5);
        const float V[3] = {P[0] - L3.x, P[1] - L3.y, P[2] - L3.z};
        const float iv = 1.0f / std::sqrt(std::max(dot3(V, V), 1e-30f));
        const float vn = dot3(V, N);
        float Re[3] = {V[0] - 2 * vn * N[0], V[1] - 2 * vn * N[1], V[2] - 2 * vn * N[2]};
        const float re[3] = {Re[0] * L0.x + Re[1] * L1.x + Re[2] * L2.x, Re[0] * L0.y + Re[1] * L1.y + Re[2] * L2.y,
                             Re[0] * L0.z + Re[1] * L1.z + Re[2] * L2.z};
        float th;
        if (re[0] >= re[2])
            th = (re[0] >= -re[2]) ? re[2] / re[0] : 6 - re[0] / re[2];
        else
            th = (re[0] >= -re[2]) ? 2 - re[0] / re[2] : 4 + re[2] / re[0];
        const float y = re[1] * iv;
        ST[0] = L0.w * th + L1.w;
        ST[1] = L2.w * (y * y * y + 2 * y) + L3.w;
        const V4 k = L4 + L5 * std::min(vn * iv, 0.0f);
        c = {std::trunc(c.x * k.x), std::trunc(c.y * k.y), std::trunc(c.z * k.z), std::trunc(c.w * k.w)};
        break;
    }
    case P_CONST: {
        const V4 m = LB(d, 0), a = LB(d, 2), hi = LB(d, 1);
        c = vclamp({c.x * m.x + a.x, c.y * m.y + a.y, c.z * m.z + a.z, c.w * m.w + a.w}, hi);
        break;
    }
    case P_FLARE: {
        const V4 l0 = LB(d, 0);
        c = {std::min(c.x * l0.x, 255.0f), std::min(c.y * l0.y, 255.0f), std::min(c.z * l0.z, 255.0f),
             std::min(c.w * d.flareOcc / 255.0f, 255.0f)};
        break;
    }
    default:
        break;
    }
    const float *m = d.vu->m;
    for (int k = 0; k < 4; k++)
        o.pc[k] = P[0] * m[k] + P[1] * m[4 + k] + P[2] * m[8 + k] + m[12 + k];
    o.st[0] = ST[0] * d.texW;
    o.st[1] = ST[1] * d.texH;
    o.col[0] = c.x;
    o.col[1] = c.y;
    o.col[2] = c.z;
    o.col[3] = c.w;
    return o;
}

/* project_vu1: into a GS window vertex. */
gpu::Vertex project(const Draw &d, const Clip &v)
{
    const PglrVu1 &vu = *d.vu;
    const float w = v.pc[3];
    const float q = 1.0f / w;
    gpu::Vertex o;
    o.x = vu.viewScale[0] * v.pc[0] * q + vu.viewCenter[0] - d.ofx;
    o.y = vu.viewScale[1] * v.pc[1] * q + vu.viewCenter[1] - d.ofy;
    float Z;
    if (d.zMode != 0)
        Z = d.zA + d.zB * q;
    else
        Z = vu.viewScale[2] * v.pc[2] * q + vu.viewCenter[2];
    o.z = std::min(std::max(Z * d.zNorm, 0.0f), 1.0f);
    o.s = v.st[0] * q;
    o.t = v.st[1] * q;
    o.q = q;
    uint8_t b[4];
    for (int k = 0; k < 4; k++)
        b[k] = (uint8_t)std::min(std::max(v.col[k], 0.0f), 255.0f);
    memcpy(&o.rgba, b, 4);
    o.fog = std::min(std::max(vu.viewCenter[3] + vu.viewScale[3] * std::min(w, vu.limits[3]) * q, 0.0f), 255.0f);
    return o;
}

/* The clipper's planes as distances (inside >= 0): the guard band |x|,
 * |y| <= 2w and |z| <= w. */
inline float clip_dist(const float *p, int k)
{
    switch (k) {
    case 0: return 2 * p[3] - p[0];
    case 1: return 2 * p[3] + p[0];
    case 2: return 2 * p[3] - p[1];
    case 3: return 2 * p[3] + p[1];
    case 4: return p[3] - p[2];
    default: return p[3] + p[2];
    }
}

Clip clip_lerp(const Clip &a, const Clip &b, float t)
{
    Clip o;
    for (int k = 0; k < 4; k++) {
        o.pc[k] = a.pc[k] + (b.pc[k] - a.pc[k]) * t;
        o.col[k] = a.col[k] + (b.col[k] - a.col[k]) * t;
    }
    for (int k = 0; k < 2; k++)
        o.st[k] = a.st[k] + (b.st[k] - a.st[k]) * t;
    o.hide = a.hide + (b.hide - a.hide) * t;
    return o;
}

std::vector<gpu::Vertex> g_out;

/* A triangle's piece projected: culled by its winding, else drawn. */
void emit(const Draw &d, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c)
{
    if (d.cull != 0) {
        const float cross = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        if ((d.cull == 1 && cross > 0) || (d.cull == 2 && cross < 0))
            return;
    }
    g_out.push_back(a);
    g_out.push_back(b);
    g_out.push_back(c);
}

/* gs_vu1: a triangle (its first vertex the kicking one) clipped and
 * projected. */
void triangle(const Draw &d, const Clip &t0, const Clip &t1, const Clip &t2)
{
    if (d.hide && t0.hide > 0.5f && t1.hide > 0.5f && t2.hide > 0.5f)
        return;                             /* (inside the hide box: the cockpit camera's driver's head) */
    bool inside = true;
    for (int k = 0; k < 6; k++) {
        const float d0 = clip_dist(t0.pc, k), d1 = clip_dist(t1.pc, k), d2 = clip_dist(t2.pc, k);
        if (d0 < 0 && d1 < 0 && d2 < 0)
            return;
        if (d0 < 0 || d1 < 0 || d2 < 0)
            inside = false;
    }
    if (inside) {
        gpu::Vertex a = project(d, t0), b = project(d, t1), c = project(d, t2);
        if (d.flat)
            b.rgba = c.rgba = a.rgba;
        emit(d, a, b, c);
        return;
    }
    Clip poly[9], next[9];
    poly[0] = t0;
    poly[1] = t1;
    poly[2] = t2;
    int n = 3;
    for (int p = 0; p < 6; p++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const Clip &a = poly[i];
            const Clip &b = poly[i + 1 < n ? i + 1 : 0];
            const float da = clip_dist(a.pc, p), db = clip_dist(b.pc, p);
            if (da >= 0 && m < 9)
                next[m++] = a;
            if ((da >= 0) != (db >= 0) && m < 9)
                next[m++] = clip_lerp(a, b, da / (da - db));
        }
        n = m;
        for (int j = 0; j < n; j++)
            poly[j] = next[j];
        if (n < 3)
            return;
    }
    gpu::Vertex pv[9];
    for (int i = 0; i < n; i++) {
        if (d.flat)
            memcpy(poly[i].col, t0.col, sizeof(t0.col));
        pv[i] = project(d, poly[i]);
    }
    for (int v = 1; v + 1 < n; v++)
        emit(d, pv[0], pv[v], pv[v + 1]);
}

/* vu1_depth: the GS Z from w where the projection is perspective. */
void depth_from_w(const PglrVu1 &vu, Draw &d)
{
    const float *m = vu.m;
    double ww = 0, zw = 0, zz = 0;
    for (int r = 0; r < 3; r++) {
        ww += (double)m[r * 4 + 3] * m[r * 4 + 3];
        zw += (double)m[r * 4 + 2] * m[r * 4 + 3];
        zz += (double)m[r * 4 + 2] * m[r * 4 + 2];
    }
    d.zMode = 0;
    if (ww <= 1e-20)
        return;
    const double ac = zw / ww;
    double res = 0;
    for (int r = 0; r < 3; r++) {
        const double e = m[r * 4 + 2] - ac * m[r * 4 + 3];
        res += e * e;
    }
    if (res > 1e-10 * zz)
        return;
    const double tz = m[14], tw = m[15];
    double a = ac, b = tz - ac * tw;
    if (vu.projZ[2] != 0.0f) {
        const double ap = vu.projZ[0], bp = vu.projZ[1];
        if (std::fabs(ac - ap) <= 1e-5 * std::fabs(ap) &&
            std::fabs((tz - ap * tw) - bp) <= 1e-5 * (std::fabs(tz) + std::fabs(ap * tw) + std::fabs(bp))) {
            a = ap;
            b = bp;
        }
    }
    d.zMode = 1;
    d.zA = (float)((double)vu.viewScale[2] * a + vu.viewCenter[2]);
    d.zB = (float)((double)vu.viewScale[2] * b);
}

float z_norm(uint8_t zpsm)
{
    switch (zpsm & 0x0F) {
    case 0x0: return 1.0f / 4294967296.0f;
    case 0x2:
    case 0xA: return 1.0f / 65536.0f;
    default: return 1.0f / 16777216.0f;
    }
}

/* The draw's shared values, under the GS state PRIM prim leaves. */
bool begin_draw(const PglrVu1 &vu, uint32_t prim, Draw &d)
{
    exec_vu1_begin(prim);
    const Vu1View &view = exec_vu1_view();
    if (vu.prog == 0 || view.skip)
        return false;
    d.vu = &vu;
    d.texW = view.texW;
    d.texH = view.texH;
    d.ofx = view.ofx;
    d.ofy = view.ofy;
    d.zNorm = z_norm(view.zpsm);
    d.flat = !view.iip;
    depth_from_w(vu, d);
    const uint32_t off = vu.prog >= 0x33E ? vu.prog - 0x33E : vu.prog - 0x320;
    d.cull = off == 0x0A ? 1 : off == 0x14 ? 2 : 0;
    const bool mirrored = (vu.viewScale[0] < 0) != (vu.viewScale[1] > 0);
    if (mirrored && d.cull != 0)
        d.cull = 3 - d.cull;
    return true;
}

/* A triangle list (absolute indices into verts) drawn. */
void draw_indexed(const Draw &d, const gt3vif::Vertex *verts, size_t nVerts, const uint32_t *idx, size_t nIdx)
{
    static std::vector<Clip> clips;
    static std::vector<uint8_t> done;
    clips.resize(nVerts);
    done.assign(nVerts, 0);
    g_out.clear();
    for (size_t i = 0; i + 2 < nIdx; i += 3) {
        const uint32_t a = idx[i], b = idx[i + 1], c = idx[i + 2];
        if (a >= nVerts || b >= nVerts || c >= nVerts)
            continue;
        for (uint32_t k : {a, b, c})
            if (!done[k]) {
                clips[k] = vertex(d, verts[k]);
                done[k] = 1;
            }
        triangle(d, clips[a], clips[b], clips[c]);
    }
    if (!g_out.empty())
        exec_vu1_triangles(g_out.data(), (int)g_out.size());
}

/* The meshes of the models (pgl_models.cpp's role): decoded at first
 * draw, again when the game rebuilt the model. */
struct MeshEntry {
    gt3vif::Mesh mesh;
    bool ok = false;
    uint64_t lastFrame = 0;
};
std::unordered_map<const void *, std::unique_ptr<MeshEntry>> g_meshes;
gt3vif::Mesh g_partMesh;                    /* a part decoded for one draw (preXyz) */
std::vector<gt3vif::Vertex> g_verts;
std::vector<uint32_t> g_index;
uint64_t g_frame = 0;

const gt3vif::Mesh *mesh_of(const PglrModelPart &part)
{
    if (part.model == nullptr)
        return nullptr;
    if (part.preXyz != nullptr) {
        /* positions put in front of the part this frame: the part alone,
         * decoded for this draw */
        const gt3vif::VifModelHeader *hdr = static_cast<const gt3vif::VifModelHeader *>(part.model);
        if (part.part < 0 || part.part >= hdr->nParts)
            return nullptr;
        const gt3vif::VifPartRecord *rec = reinterpret_cast<const gt3vif::VifPartRecord *>(hdr + 1) + part.part;
        gt3vif::DecodeOptions opt;
        opt.preXyz = part.preXyz;
        opt.preXyzCount = part.preXyzCount;
        g_partMesh.clear();
        g_partMesh.mode = hdr->mode;
        g_partMesh.scaleFlags = hdr->scaleFlags;
        if (!gt3vif::decodePart(reinterpret_cast<const void *>((uintptr_t)rec->data), rec->qwc, rec->tex,
                                (uint16_t)part.part, hdr->mode, opt, g_partMesh))
            return nullptr;
        return &g_partMesh;
    }
    std::unique_ptr<MeshEntry> &e = g_meshes[part.model];
    if (!e) {
        e.reset(new MeshEntry);
#if UINTPTR_MAX == 0xFFFFFFFFu
        e->ok = gt3vif::decodeModel(part.model, e->mesh);
#else
        e->ok = false;                      /* (the game's 32-bit pointers: a 32-bit build only) */
#endif
        if (!e->ok)
            log_once("gsr-mesh", "gsr: a VifModel could not be decoded");
    }
    e->lastFrame = g_frame;
    return e->ok ? &e->mesh : nullptr;
}

} // namespace

/* ======================================================================== */

void vu1_strip(const CmdStrip &c)
{
    Draw d;
    if (!begin_draw(c.vu, c.prim, d))
        return;
    const int n = c.n;
    g_verts.assign((size_t)n, gt3vif::Vertex());
    for (int i = 0; i < n; i++) {
        gt3vif::Vertex &v = g_verts[(size_t)i];
        memset(&v, 0, sizeof(v));
        memcpy(v.pos, c.xyz + 3 * i, 12);
        memcpy(v.pos2, v.pos, 12);
        if (c.st != nullptr) {
            memcpy(v.st, c.st + 2 * i, 8);
            memcpy(v.st2, v.st, 8);
        }
        const uint32_t col = c.rgba != nullptr ? c.rgba[i] : c.constRgba;
        memcpy(v.rgba, &col, 4);
        memcpy(v.rgba2, &col, 4);
    }
    g_index.clear();
    uint32_t o = 0;
    for (int k = 0; k < c.nStrips && o < (uint32_t)n; k++) {
        uint32_t len = c.lengths[k];
        if (o + len > (uint32_t)n)
            len = (uint32_t)n - o;
        for (uint32_t i = 0; i + 2 < len; i++) {
            const uint32_t a = o + i;
            if ((i & 1) == 0) {
                g_index.push_back(a + 2);
                g_index.push_back(a);
                g_index.push_back(a + 1);
            } else {
                g_index.push_back(a + 2);
                g_index.push_back(a + 1);
                g_index.push_back(a);
            }
        }
        o += len;
    }
    static const float kZero[16][4] = {};
    d.L = kZero;
    draw_indexed(d, g_verts.data(), g_verts.size(), g_index.data(), g_index.size());
}

void vu1_tri16(const CmdTri16 &c)
{
    if (c.nTris <= 0 || c.xyzw == nullptr)
        return;
    Draw d;
    if (!begin_draw(c.vu, c.prim, d))
        return;
    const int n = c.nTris * 3;
    g_verts.assign((size_t)n, gt3vif::Vertex());
    for (int i = 0; i < n; i++) {
        gt3vif::Vertex &v = g_verts[(size_t)i];
        memset(&v, 0, sizeof(v));
        for (int k = 0; k < 3; k++)
            v.pos[k] = v.pos2[k] = (float)c.xyzw[4 * i + k];
        if (c.st != nullptr) {
            v.st[0] = v.st2[0] = (float)c.st[2 * i] / 4096.0f;
            v.st[1] = v.st2[1] = (float)c.st[2 * i + 1] / 4096.0f;
        }
        const uint32_t col = c.rgba != nullptr ? c.rgba[i] : 0x80808080u;
        memcpy(v.rgba, &col, 4);
        memcpy(v.rgba2, &col, 4);
    }
    g_index.clear();
    for (int t = 0; t < c.nTris; t++) {
        g_index.push_back((uint32_t)(3 * t + 2));
        g_index.push_back((uint32_t)(3 * t));
        g_index.push_back((uint32_t)(3 * t + 1));
    }
    static const float kZero[16][4] = {};
    d.L = kZero;
    draw_indexed(d, g_verts.data(), g_verts.size(), g_index.data(), g_index.size());
}

void vu1_model(const CmdModel &c)
{
    const gt3vif::Mesh *mesh = mesh_of(c.part);
    if (mesh == nullptr)
        return;
    int program, e;
    if (!light_program(c.part.lightProg, program, e)) {
        char key[40];
        snprintf(key, sizeof(key), "gsr-vu1prog-%X", c.part.lightProg);
        log_once(key, "gsr: unknown VU1 lighting program 0x%X: drawn unlit", c.part.lightProg);
    }
    float occ = 0;
    if (program == P_FLARE) {
        /* the occlusion texel's R byte: the strip the frame's queries wrote,
         * or the CPU's copy of the game; 0: not drawn */
        if (c.part.flareStripH > 0 && c.part.flareQ >= 0)
            occ = (float)(vram_read32(c.part.flareStripBlock, 1, (uint32_t)(c.part.flareQ & 63),
                                      (uint32_t)(c.part.flareQ >> 6)) & 0xFF);
        else if (c.part.flareResults != nullptr)
            occ = (float)(c.part.flareResults[c.part.flareIndex] & 0xFF);
        if (occ == 0)
            return;
    }
    for (size_t bi = 0; bi < mesh->batches.size(); bi++) {
        const gt3vif::Batch &bt = mesh->batches[bi];
        if (bt.part != (uint16_t)c.part.part || bt.indexCount == 0)
            continue;
        if (bt.flags & (gt3vif::BATCH_NO_GIFTAG | gt3vif::BATCH_NOT_TRIANGLES))
            continue;
        const uint32_t prim = ((uint32_t)bt.prim & ~c.part.primMask) | (c.part.primAttr & c.part.primMask);
        Draw d;
        if (!begin_draw(c.vu, prim, d))
            continue;
        d.L = c.part.light;
        d.program = program;
        d.e = e;
        d.format = (int)(mesh->mode >> 5);
        d.morph = c.part.morphWeight;
        d.flareOcc = occ;
        if (c.part.hideOn == 1.0f) {
            d.hide = true;
            memcpy(d.hideC, c.part.hideC, sizeof(d.hideC));
            memcpy(d.hideH, c.part.hideH, sizeof(d.hideH));
        }
        if ((size_t)bt.firstIndex + bt.indexCount > mesh->indices.size())
            continue;
        draw_indexed(d, mesh->vertices.data(), mesh->vertices.size(), mesh->indices.data() + bt.firstIndex,
                     bt.indexCount);
    }
}

void vu1_model_written(const void *model)
{
    g_meshes.erase(model);
}

void vu1_end_frame()
{
    g_frame++;
    if (g_frame % 600 != 0)
        return;
    for (auto it = g_meshes.begin(); it != g_meshes.end();)
        it = g_frame - it->second->lastFrame > 1800 ? g_meshes.erase(it) : std::next(it);
}

} /* namespace gsr */
