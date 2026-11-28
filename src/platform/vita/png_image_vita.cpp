/* png_image_vita.cpp - PNG pictures on the PS Vita (png_image.h; the PC's is
 * Windows' WIC, png_image.cpp).
 *
 * Decoding: every PNG colour type and bit depth (grey, RGB, palette with
 * its tRNS, grey + alpha, RGBA; 1..16 bits), Adam7 interlacing too, the
 * IDAT stream through the launcher's inflate (src/launcher/inflate.h); the
 * physical resolution (pHYs) as WIC gives it: aspect = y / x.  Encoding:
 * RGBA or RGB (alpha false: an opaque picture), 8 bits, the zlib stream in
 * stored blocks (no compression: the screenshots and the movies' first
 * frames, written rarely), pHYs from the aspect. */
#include "platform/png_image.h"

#include "launcher/inflate.h"
#include "platform/compat/utf.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace png_image {
namespace {

uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int paeth(int a, int b, int c)
{
    const int p = a + b - c;
    const int pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c;
}

/* Undoes the filters of `rows` rows of `stride` bytes (+1 filter byte each)
 * in place; bpp: bytes per complete pixel (at least 1). */
bool unfilter(uint8_t *p, int rows, size_t stride, int bpp, std::vector<uint8_t> *out)
{
    out->assign((size_t)rows * stride, 0);
    const uint8_t *prev = nullptr;
    for (int y = 0; y < rows; y++) {
        const uint8_t f = p[0];
        const uint8_t *in = p + 1;
        uint8_t *o = &(*out)[(size_t)y * stride];
        for (size_t x = 0; x < stride; x++) {
            const int a = x >= (size_t)bpp ? o[x - bpp] : 0;
            const int b = prev != nullptr ? prev[x] : 0;
            const int c = (prev != nullptr && x >= (size_t)bpp) ? prev[x - bpp] : 0;
            int v = in[x];
            switch (f) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) >> 1; break;
            case 4: v += paeth(a, b, c); break;
            default: return false;
            }
            o[x] = (uint8_t)v;
        }
        prev = o;
        p += stride + 1;
    }
    return true;
}

struct Header {
    int w = 0, h = 0, depth = 0, type = 0, interlace = 0;
    int channels() const { return type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : 4; }
    size_t stride(int width) const { return ((size_t)width * channels() * depth + 7) / 8; }
    int bpp() const { return (channels() * depth + 7) / 8; }
};

/* A sample of row r (unfiltered) at pixel x, channel c, scaled to 8 bits. */
inline int sample(const Header &hd, const uint8_t *row, int x, int c)
{
    const int ch = hd.channels();
    switch (hd.depth) {
    case 16: return row[((size_t)x * ch + c) * 2];
    case 8: return row[(size_t)x * ch + c];
    default: {
        const int bits = hd.depth;
        const size_t bit = (size_t)x * bits;
        const int v = (row[bit >> 3] >> (8 - bits - (int)(bit & 7))) & ((1 << bits) - 1);
        return hd.type == 3 ? v : v * 255 / ((1 << bits) - 1);
    }
    }
}

/* The raw (unscaled) value, for the palette index and the tRNS key. */
inline int raw(const Header &hd, const uint8_t *row, int x, int c)
{
    const int ch = hd.channels();
    if (hd.depth == 16)
        return row[((size_t)x * ch + c) * 2] << 8 | row[((size_t)x * ch + c) * 2 + 1];
    if (hd.depth == 8)
        return row[(size_t)x * ch + c];
    const size_t bit = (size_t)x * hd.depth;
    return (row[bit >> 3] >> (8 - hd.depth - (int)(bit & 7))) & ((1 << hd.depth) - 1);
}

void put_pixels(const Header &hd, const std::vector<uint8_t> &rows, int pw, int ph, size_t stride,
                const std::vector<uint8_t> &pal, const std::vector<uint8_t> &trns, int x0, int y0, int dx, int dy,
                std::vector<uint8_t> *rgba)
{
    for (int y = 0; y < ph; y++) {
        const uint8_t *row = &rows[(size_t)y * stride];
        for (int x = 0; x < pw; x++) {
            uint8_t *o = &(*rgba)[(((size_t)(y0 + y * dy)) * hd.w + (x0 + x * dx)) * 4];
            uint8_t r, g, b, a = 255;
            switch (hd.type) {
            case 0: {
                r = g = b = (uint8_t)sample(hd, row, x, 0);
                if (trns.size() >= 2 && raw(hd, row, x, 0) == (trns[0] << 8 | trns[1]))
                    a = 0;
                break;
            }
            case 2: {
                r = (uint8_t)sample(hd, row, x, 0);
                g = (uint8_t)sample(hd, row, x, 1);
                b = (uint8_t)sample(hd, row, x, 2);
                if (trns.size() >= 6 && raw(hd, row, x, 0) == (trns[0] << 8 | trns[1]) &&
                    raw(hd, row, x, 1) == (trns[2] << 8 | trns[3]) && raw(hd, row, x, 2) == (trns[4] << 8 | trns[5]))
                    a = 0;
                break;
            }
            case 3: {
                const int i = raw(hd, row, x, 0);
                r = (size_t)i * 3 + 2 < pal.size() ? pal[(size_t)i * 3] : 0;
                g = (size_t)i * 3 + 2 < pal.size() ? pal[(size_t)i * 3 + 1] : 0;
                b = (size_t)i * 3 + 2 < pal.size() ? pal[(size_t)i * 3 + 2] : 0;
                a = (size_t)i < trns.size() ? trns[(size_t)i] : 255;
                break;
            }
            case 4:
                r = g = b = (uint8_t)sample(hd, row, x, 0);
                a = (uint8_t)sample(hd, row, x, 1);
                break;
            default:
                r = (uint8_t)sample(hd, row, x, 0);
                g = (uint8_t)sample(hd, row, x, 1);
                b = (uint8_t)sample(hd, row, x, 2);
                a = (uint8_t)sample(hd, row, x, 3);
                break;
            }
            o[0] = r;
            o[1] = g;
            o[2] = b;
            o[3] = a;
        }
    }
}

/* ---- writing ---- */

uint32_t adler32(const uint8_t *p, size_t n)
{
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; i++) {
        a = (a + p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

void put32(std::string &s, uint32_t v)
{
    s += (char)(v >> 24);
    s += (char)(v >> 16);
    s += (char)(v >> 8);
    s += (char)v;
}

void chunk(std::string &out, const char *type, const std::string &data)
{
    put32(out, (uint32_t)data.size());
    std::string body = std::string(type, 4) + data;
    out += body;
    put32(out, inflate::crc32(0, (const uint8_t *)body.data(), body.size()));
}

} // namespace

bool decode(const void *data, size_t size, std::vector<uint8_t> *rgba, int *w, int *h, double *aspect)
{
    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    const uint8_t *p = static_cast<const uint8_t *>(data);
    if (p == nullptr || size < 8 || memcmp(p, kSig, 8) != 0)
        return false;
    Header hd;
    std::vector<uint8_t> idat, pal, trns;
    double asp = 1.0;
    for (size_t at = 8; at + 12 <= size;) {
        const uint32_t len = be32(p + at);
        if (len > size - at - 12)
            return false;
        const uint8_t *type = p + at + 4, *d = p + at + 8;
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            hd.w = (int)be32(d);
            hd.h = (int)be32(d + 4);
            hd.depth = d[8];
            hd.type = d[9];
            hd.interlace = d[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            pal.assign(d, d + len);
        } else if (!memcmp(type, "tRNS", 4)) {
            trns.assign(d, d + len);
        } else if (!memcmp(type, "pHYs", 4) && len >= 9) {
            const uint32_t x = be32(d), y = be32(d + 4);
            if (x > 0 && y > 0)
                asp = (double)y / (double)x;
        } else if (!memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), d, d + len);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + len;
    }
    if (hd.w <= 0 || hd.h <= 0 || hd.w > kMaxSide || hd.h > kMaxSide || idat.size() < 2 ||
        (uint64_t)hd.w * hd.h * 4 > kMaxBytes)
        return false;
    if (!(hd.depth == 1 || hd.depth == 2 || hd.depth == 4 || hd.depth == 8 || hd.depth == 16) ||
        !(hd.type == 0 || hd.type == 2 || hd.type == 3 || hd.type == 4 || hd.type == 6))
        return false;
    /* the passes' raw sizes (Adam7: seven sub-pictures) */
    static const int kX0[7] = {0, 4, 0, 2, 0, 1, 0}, kY0[7] = {0, 0, 4, 0, 2, 0, 1};
    static const int kDx[7] = {8, 8, 4, 4, 2, 2, 1}, kDy[7] = {8, 8, 8, 4, 4, 2, 2};
    const int passes = hd.interlace ? 7 : 1;
    size_t total = 0;
    for (int k = 0; k < passes; k++) {
        const int pw = hd.interlace ? (hd.w - kX0[k] + kDx[k] - 1) / kDx[k] : hd.w;
        const int ph = hd.interlace ? (hd.h - kY0[k] + kDy[k] - 1) / kDy[k] : hd.h;
        if (pw > 0 && ph > 0)
            total += (size_t)ph * (hd.stride(pw) + 1);
    }
    std::vector<uint8_t> raw;
    std::wstring err;
    /* (the zlib stream: its 2-byte header, the deflate data, its checksum) */
    if (!inflate::inflate_raw(idat.data() + 2, idat.size() - 2, total, &raw, &err) || raw.size() < total)
        return false;
    rgba->assign((size_t)hd.w * hd.h * 4, 0);
    size_t at = 0;
    for (int k = 0; k < passes; k++) {
        const int pw = hd.interlace ? (hd.w - kX0[k] + kDx[k] - 1) / kDx[k] : hd.w;
        const int ph = hd.interlace ? (hd.h - kY0[k] + kDy[k] - 1) / kDy[k] : hd.h;
        if (pw <= 0 || ph <= 0)
            continue;
        const size_t stride = hd.stride(pw);
        std::vector<uint8_t> rows;
        if (!unfilter(&raw[at], ph, stride, hd.bpp(), &rows))
            return false;
        put_pixels(hd, rows, pw, ph, stride, pal, trns, hd.interlace ? kX0[k] : 0, hd.interlace ? kY0[k] : 0,
                   hd.interlace ? kDx[k] : 1, hd.interlace ? kDy[k] : 1, rgba);
        at += (size_t)ph * (stride + 1);
    }
    *w = hd.w;
    *h = hd.h;
    if (aspect != nullptr)
        *aspect = asp;
    return true;
}

bool encode_file(const std::wstring &path, const uint8_t *rgba, int w, int h, double aspect, bool alpha)
{
    if (rgba == nullptr || w <= 0 || h <= 0 || !(aspect > 0.0))
        return false;
    const int ch = alpha ? 4 : 3;
    std::string rows;
    rows.reserve((size_t)h * ((size_t)w * ch + 1));
    for (int y = 0; y < h; y++) {
        rows += '\0';
        for (int x = 0; x < w; x++)
            rows.append((const char *)rgba + ((size_t)y * w + x) * 4, (size_t)ch);
    }
    /* zlib: stored blocks of at most 65535 bytes */
    std::string z = "\x78\x01";
    for (size_t at = 0; at < rows.size() || at == 0;) {
        const size_t n = std::min<size_t>(65535, rows.size() - at);
        const bool last = at + n >= rows.size();
        z += (char)(last ? 1 : 0);
        z += (char)(n & 0xFF);
        z += (char)(n >> 8);
        z += (char)(~n & 0xFF);
        z += (char)((~n >> 8) & 0xFF);
        z.append(rows, at, n);
        at += n;
        if (last)
            break;
    }
    put32(z, adler32((const uint8_t *)rows.data(), rows.size()));
    std::string png = "\x89PNG\r\n\x1A\n";
    std::string ihdr;
    put32(ihdr, (uint32_t)w);
    put32(ihdr, (uint32_t)h);
    ihdr += (char)8;
    ihdr += (char)(alpha ? 6 : 2);
    ihdr += std::string(3, '\0');
    chunk(png, "IHDR", ihdr);
    std::string phys;
    const uint32_t kPpm = 3780;             /* 96 dpi */
    put32(phys, (uint32_t)(kPpm / aspect + 0.5));
    put32(phys, kPpm);
    phys += (char)1;
    chunk(png, "pHYs", phys);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", std::string());
    /* written whole beside, then renamed over (as the PC's) */
    const std::string p = pcutf::to_utf8(path), part = p + ".part";
    FILE *f = fopen(part.c_str(), "wb");
    if (f == nullptr)
        return false;
    const bool ok = fwrite(png.data(), 1, png.size(), f) == png.size();
    if (fclose(f) != 0 || !ok) {
        remove(part.c_str());
        return false;
    }
    remove(p.c_str());
    return rename(part.c_str(), p.c_str()) == 0;
}

Session::Session() : com_(false), wic_(nullptr) {}
Session::~Session() {}

bool Session::decode(const void *data, size_t size, std::vector<uint8_t> *rgba, int *w, int *h, double *aspect)
{
    return png_image::decode(data, size, rgba, w, h, aspect);
}

bool Session::encode_file(const std::wstring &path, const uint8_t *rgba, int w, int h, double aspect, bool alpha)
{
    return png_image::encode_file(path, rgba, w, h, aspect, alpha);
}

} // namespace png_image
