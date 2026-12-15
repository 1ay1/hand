// codecs.cpp -- see codecs.hpp.

#include <hand/core/codecs.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#if MAYAG_OS_POSIX
#include <dlfcn.h>
#define HAND_CODECS_DL 1
#if __has_include(<gif_lib.h>)
#include <gif_lib.h>
#define HAND_CODECS_GIF 1
#endif
#endif

namespace hand::codecs {

namespace {

#ifdef HAND_CODECS_DL
void* open_any(std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (void* h = dlopen(n, RTLD_NOW | RTLD_LOCAL)) return h;
    return nullptr;
}
template <class F>
F sym(void* lib, const char* name) {
    return lib != nullptr ? reinterpret_cast<F>(dlsym(lib, name)) : nullptr;
}

// ── JPEG: libturbojpeg's TurboJPEG API ──
struct Jpeg {
    using Init = void* (*)();
    using Header = int (*)(void*, const unsigned char*, unsigned long, int*, int*, int*, int*);
    using Decompress = int (*)(void*, const unsigned char*, unsigned long, unsigned char*, int, int, int, int, int);
    using Destroy = int (*)(void*);
    Init init = nullptr;
    Header header = nullptr;
    Decompress decompress = nullptr;
    Destroy destroy = nullptr;
    Jpeg() {
        void* lib = open_any({"libturbojpeg.so.0", "libturbojpeg.so", "libturbojpeg.dylib", "libturbojpeg.0.dylib"});
        init = sym<Init>(lib, "tjInitDecompress");
        header = sym<Header>(lib, "tjDecompressHeader3");
        decompress = sym<Decompress>(lib, "tjDecompress2");
        destroy = sym<Destroy>(lib, "tjDestroy");
    }
    [[nodiscard]] bool ok() const { return init && header && decompress && destroy; }
};

bool jpeg(std::span<const std::uint8_t> b, Frames& out) {
    if (b.size() < 4 || b[0] != 0xFF || b[1] != 0xD8) return false;
    static const Jpeg j;
    if (!j.ok()) return false;
    void* h = j.init();
    if (h == nullptr) return false;
    int w = 0, hgt = 0, sub = 0, cs = 0;
    bool ok = j.header(h, b.data(), static_cast<unsigned long>(b.size()), &w, &hgt, &sub, &cs) == 0 && w > 0 && hgt > 0 &&
              static_cast<long long>(w) * hgt <= (1LL << 28);
    std::vector<std::uint8_t> px;
    if (ok) {
        px.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(hgt) * 4);
        constexpr int kRGBA = 7;   // TJPF_RGBA
        ok = j.decompress(h, b.data(), static_cast<unsigned long>(b.size()), px.data(), w, 0, hgt, kRGBA, 0) == 0;
    }
    j.destroy(h);
    if (!ok) return false;
    out.width = w;
    out.height = hgt;
    out.rgba.push_back(std::move(px));
    out.delay_ms.push_back(0);
    return true;
}

// ── WebP: libwebp's simple decoder ──
bool webp(std::span<const std::uint8_t> b, Frames& out) {
    if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WEBP", 4) != 0) return false;
    using Decode = std::uint8_t* (*)(const std::uint8_t*, std::size_t, int*, int*);
    using Free = void (*)(void*);
    static void* lib = open_any({"libwebp.so.7", "libwebp.so", "libwebpdecoder.so.3", "libwebp.7.dylib", "libwebp.dylib"});
    static const auto decode = sym<Decode>(lib, "WebPDecodeRGBA");
    static const auto release = sym<Free>(lib, "WebPFree");
    if (decode == nullptr) return false;
    int w = 0, h = 0;
    std::uint8_t* px = decode(b.data(), b.size(), &w, &h);
    if (px == nullptr) return false;
    out.width = w;
    out.height = h;
    out.rgba.emplace_back(px, px + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    out.delay_ms.push_back(0);
    if (release != nullptr) release(px);
    else std::free(px);   // older libwebp: malloc'd
    return true;
}

#ifdef HAND_CODECS_GIF
// ── GIF: giflib, every frame composed as a browser shows it ──
struct Gif {
    using Open = GifFileType* (*)(void*, InputFunc, int*);
    using Slurp = int (*)(GifFileType*);
    using Close = int (*)(GifFileType*, int*);
    Open open = nullptr;
    Slurp slurp = nullptr;
    Close close = nullptr;
    Gif() {
        void* lib = open_any({"libgif.so.7", "libgif.so", "libgif.7.dylib", "libgif.dylib"});
        open = sym<Open>(lib, "DGifOpen");
        slurp = sym<Slurp>(lib, "DGifSlurp");
        close = sym<Close>(lib, "DGifCloseFile");
    }
};

struct Reader { std::span<const std::uint8_t> b; std::size_t at = 0; };

int read_gif(GifFileType* g, GifByteType* dst, int n) {
    auto* r = static_cast<Reader*>(g->UserData);
    const std::size_t k = std::min<std::size_t>(static_cast<std::size_t>(std::max(n, 0)), r->b.size() - r->at);
    std::memcpy(dst, r->b.data() + r->at, k);
    r->at += k;
    return static_cast<int>(k);
}

bool gif(std::span<const std::uint8_t> b, Frames& out) {
    if (b.size() < 6 || std::memcmp(b.data(), "GIF8", 4) != 0) return false;
    static const Gif lib;
    if (lib.open == nullptr || lib.slurp == nullptr || lib.close == nullptr) return false;
    Reader r{b};
    int err = 0;
    GifFileType* g = lib.open(&r, read_gif, &err);
    if (g == nullptr) return false;
    if (lib.slurp(g) != GIF_OK || g->ImageCount <= 0 || g->SWidth <= 0 || g->SHeight <= 0 ||
        static_cast<long long>(g->SWidth) * g->SHeight > (1LL << 26)) {
        lib.close(g, &err);
        return false;
    }
    const int W = g->SWidth, H = g->SHeight;
    std::vector<std::uint8_t> canvas(static_cast<std::size_t>(W) * H * 4, 0), saved;
    out.width = W;
    out.height = H;
    for (int i = 0; i < g->ImageCount && i < 4096; ++i) {
        const SavedImage& im = g->SavedImages[i];
        int disposal = 0, delay = 10, transparent = -1;
        for (int e = 0; e < im.ExtensionBlockCount; ++e) {
            const ExtensionBlock& x = im.ExtensionBlocks[e];
            if (x.Function == GRAPHICS_EXT_FUNC_CODE && x.ByteCount >= 4) {
                disposal = (x.Bytes[0] >> 2) & 7;
                delay = x.Bytes[1] | (x.Bytes[2] << 8);
                if (x.Bytes[0] & 1) transparent = x.Bytes[3];
            }
        }
        const ColorMapObject* cm = im.ImageDesc.ColorMap ? im.ImageDesc.ColorMap : g->SColorMap;
        if (cm == nullptr || im.RasterBits == nullptr) continue;
        if (disposal == 3) saved = canvas;
        const int L = im.ImageDesc.Left, T = im.ImageDesc.Top, fw = im.ImageDesc.Width, fh = im.ImageDesc.Height;
        for (int y = 0; y < fh; ++y) {
            if (T + y < 0 || T + y >= H) continue;
            for (int x = 0; x < fw; ++x) {
                if (L + x < 0 || L + x >= W) continue;
                const int ci = im.RasterBits[static_cast<std::size_t>(y) * fw + x];
                if (ci == transparent || ci >= cm->ColorCount) continue;
                std::uint8_t* p = &canvas[(static_cast<std::size_t>(T + y) * W + (L + x)) * 4];
                p[0] = cm->Colors[ci].Red; p[1] = cm->Colors[ci].Green; p[2] = cm->Colors[ci].Blue; p[3] = 255;
            }
        }
        out.rgba.push_back(canvas);
        out.delay_ms.push_back(delay <= 1 ? 100 : delay * 10);   // as browsers: 0-10 ms means 100
        if (disposal == 2) {   // back to the background (clear) in the frame's rect
            for (int y = std::max(T, 0); y < std::min(T + fh, H); ++y)
                for (int x = std::max(L, 0); x < std::min(L + fw, W); ++x)
                    std::memset(&canvas[(static_cast<std::size_t>(y) * W + x) * 4], 0, 4);
        } else if (disposal == 3 && !saved.empty()) {
            canvas = saved;
        }
    }
    lib.close(g, &err);
    return !out.rgba.empty();
}
#endif
#endif

}  // namespace

bool decode_system(std::span<const std::uint8_t> bytes, Frames& out) {
    out = {};
#ifdef HAND_CODECS_DL
    if (jpeg(bytes, out) || webp(bytes, out)) return true;
#ifdef HAND_CODECS_GIF
    if (gif(bytes, out)) return true;
#endif
#endif
    (void)bytes;
    return false;
}

}  // namespace hand::codecs
