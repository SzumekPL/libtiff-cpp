#undef NDEBUG // keep asserts in Release builds
#include <tiff.hpp>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif
#ifdef _WIN32
#include <io.h>
#include <sys/locking.h>
#endif

// The wrapper against raw libtiff: the same pixels, the same bytes, the same text of the error.
// Deliberate differences (fixes):
//  1. Any error while a page is read fails the read. In C a partly decoded picture can come with some OK calls.
//  2. A codec that is not built in, a page that is too big or that cannot fit the file: refused before any decoding.
//  3. A directory chain that loops is an error. TIFFNumberOfDirectories gives the count up to the loop.
//  4. A write that fails on closing is an error. TIFFClose returns nothing.
//  5. Gray with alpha as RGBA: TIFFReadRGBAImage drops the alpha of 16 bits and does not premultiply 8 bits. Three more
//     layouts that it converts wrongly are refused (wrongInC).
//  6. An uncompressed strip that is shorter than its pixels: C fills them with whatever else is in the file.
//  7. Uncompressed tiles whose size is no multiple of 1024 bytes: C converts them to RGBA only from a mapped file.

using tif::Bytes;
using tif::errc;
namespace fs = std::filesystem;

struct Log {
    std::string first;
};
int keepFirst(TIFF*, void* user, const char*, const char* format, va_list args)
{
    char text[512];
    std::vsnprintf(text, sizeof text, format, args);
    auto& log = *static_cast<Log*>(user);
    if (log.first.empty())
        log.first = text;
    return 1;
}
int drop(TIFF*, void*, const char*, const char*, va_list) { return 1; }

struct Raw {
    Log log;
    TIFF* t;
    Raw(const fs::path& path, const char* mode)
    {
        TIFFOpenOptions* o = TIFFOpenOptionsAlloc();
        TIFFOpenOptionsSetErrorHandlerExtR(o, keepFirst, &log);
        TIFFOpenOptionsSetWarningHandlerExtR(o, drop, nullptr);
        t = TIFFOpenExt(path.string().c_str(), mode, o);
        TIFFOpenOptionsFree(o);
        if (t)
            TIFFSetFileName(t, "TIFF"); // the name that the wrapper gives: some texts have it
    }
    ~Raw()
    {
        if (t)
            TIFFClose(t);
    }
};

Bytes slurp(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    assert(b.size() == fs::file_size(path));
    return b;
}
void spill(const fs::path& path, const Bytes& b)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    assert(out.good());
}

// Fixes 2 and 6
bool refusedEarly(const tif::Error& e)
{
    const auto says = [&e](const char* text) { return e.message.find(text) != std::string::npos; };
    return e.code == errc::too_large || says("the file is too small") || says("a strip or tile has fewer") || says("is not built in");
}

// Every page of one file, both ways. Returns how many pages could be read as RGBA. "m": not mapped, as ours.
// A file that is not damaged must not be refused early, except for a codec that is not built in.
int compareRgba(const fs::path& path, bool damaged = false)
{
    Raw raw(path, "rm");
    auto r = tif::Reader::fromFile(path);
    if (!raw.t) { // C stops at a bad first page, we only cannot read that one
        assert(!r || !r->info().error().message.empty());
        return 0;
    }
    assert(r);
    int good = 0;
    std::uint32_t page = 0;
    do {
        const auto info = r->info(page);
        assert(info);
        std::uint32_t w = 0, h = 0;
        TIFFGetField(raw.t, TIFFTAG_IMAGEWIDTH, &w);
        TIFFGetField(raw.t, TIFFTAG_IMAGELENGTH, &h);
        assert(info->width == w && info->height == h);
        const auto image = r->readRgba(page);
        char why[1024] = "";
        raw.log.first.clear();
        if (!image && refusedEarly(image.error())) {
            assert(damaged || image.error().code == errc::unsupported); // do not try it in C
        } else if (!TIFFRGBAImageOK(raw.t, why)) {
            assert(!image && image.error().code == errc::unsupported);
        } else {
            std::vector<std::uint32_t> pixels(std::size_t{w} * h);
            const int ok = TIFFReadRGBAImageOriented(raw.t, w, h, pixels.data(), ORIENTATION_TOPLEFT, 1);
            if (ok && raw.log.first.empty()) {
                assert(image && image->pixels.size() == pixels.size() * 4);
                const bool straightGray = info->samplesPerPixel == 2 && info->alpha == tif::Alpha::Straight;
                for (std::size_t p = 0; p < pixels.size(); ++p) {
                    const std::uint8_t* q = &image->pixels[p * 4];
                    if (straightGray) { // fix 5
                        const std::uint32_t a = TIFFGetA(pixels[p]);
                        assert(q[0] == (TIFFGetR(pixels[p]) * a + 127) / 255 && q[1] == q[0] && q[2] == q[0] && q[3] == a);
                        continue;
                    }
                    assert(q[0] == TIFFGetR(pixels[p]) && q[1] == TIFFGetG(pixels[p]) && q[2] == TIFFGetB(pixels[p]) &&
                           q[3] == TIFFGetA(pixels[p]));
                }
                ++good;
            } else if (info->samplesPerPixel != 2) { // gray + alpha is read as samples: other texts
                const std::string ours = image ? "OK" : image.error().message;
                // An offset over 2^63: lseek refuses it on Linux, ours finds no data there
                const bool same = ours.rfind(raw.log.first, 0) == 0 ||
                                  (raw.log.first.rfind("Seek error", 0) == 0 && ours.rfind("Read error", 0) == 0);
                if (!same)
                    std::fprintf(stderr, "%s, page %u\n  C:    %s\n  ours: %s\n", path.string().c_str(), page,
                                 raw.log.first.c_str(), ours.c_str());
                assert(!image && same);
            }
        }
        ++page;
    } while (page < 5 && TIFFReadDirectory(raw.t));
    return good;
}

// The first page as samples: when read() says OK, every strip in C is OK and the bytes are the same.
// Returns whether it was OK.
template <class T>
bool compareSamples(const fs::path& path)
{
    Raw raw(path, "rm");
    auto r = tif::Reader::fromFile(path);
    if (!r)
        return false;
    const auto back = r->read<T>();
    if (!back) {
        assert(!back.error().message.empty());
        return false;
    }
    assert(raw.t);
    const auto info = r->info();
    if (info->tiled || info->planar) // compareLayouts
        return true;
    Bytes all;
    raw.log.first.clear();
    for (std::uint32_t s = 0; s < TIFFNumberOfStrips(raw.t); ++s) {
        Bytes strip(static_cast<std::size_t>(TIFFStripSize(raw.t)));
        const tmsize_t n = TIFFReadEncodedStrip(raw.t, s, strip.data(), -1);
        assert(n > 0);
        all.insert(all.end(), strip.begin(), strip.begin() + n);
    }
    assert(raw.log.first.empty() && all.size() == back->samples.size() * sizeof(T));
    assert(std::memcmp(all.data(), back->samples.data(), all.size()) == 0);
    return true;
}

template <class T>
Bytes writeRaw(const fs::path& path, const char* mode, const std::vector<T>& v, std::uint32_t w, std::uint32_t h, int samples,
               int compression, int predictor)
{
    {
        Raw raw(path, mode);
        TIFF* const t = raw.t;
        assert(t);
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, w);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, h);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, static_cast<int>(sizeof(T) * 8));
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, samples);
        TIFFSetField(t, TIFFTAG_SAMPLEFORMAT, std::is_floating_point_v<T> ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, samples > 2 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(t, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
        TIFFSetField(t, TIFFTAG_COMPRESSION, compression);
        const std::uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
        if (samples % 2 == 0)
            TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &alpha);
        if (predictor != PREDICTOR_NONE)
            TIFFSetField(t, TIFFTAG_PREDICTOR, predictor);
        TIFFSetField(t, TIFFTAG_SOFTWARE, "test");
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, std::min(TIFFDefaultStripSize(t, 0), h)); // ours never says more rows than there are
        auto copy = v;
        const std::size_t row = std::size_t{w} * static_cast<std::size_t>(samples);
        for (std::uint32_t y = 0; y < h; ++y)
            assert(TIFFWriteScanline(t, &copy[y * row], y) == 1);
        assert(TIFFWriteDirectory(t));
        assert(raw.log.first.empty());
    }
    return slurp(path);
}

template <class T>
void compareWrite(const fs::path& tmp, tif::Predictor predictor)
{
    const std::uint32_t w = 61, h = 97;
    for (int f = 0; f < 4; ++f)
        for (const auto c : {tif::Compression::None, tif::Compression::Lzw, tif::Compression::Deflate, tif::Compression::PackBits})
            for (const auto p : {tif::Predictor::None, predictor})
                for (const auto kind : {tif::Kind::Classic, tif::Kind::BigTiff}) {
                    const std::size_t row = w * static_cast<std::size_t>(f + 1), stride = row + 3;
                    std::vector<T> tight, padded;
                    for (std::uint32_t y = 0; y < h; ++y) {
                        for (std::size_t x = 0; x < row; ++x)
                            tight.push_back(static_cast<T>(x * y % 251 + x));
                        padded.insert(padded.end(), tight.end() - static_cast<std::ptrdiff_t>(row), tight.end());
                        padded.insert(padded.end(), 3, T{99});
                    }
                    auto writer = tif::Writer::toMemory(kind);
                    assert(writer);
                    tif::WriteOptions o;
                    o.compression = c;
                    o.predictor = p;
                    o.text.software = "test";
                    const auto added = writer->add(tif::BasicImageView<T>{padded, w, h, stride, static_cast<tif::PixelFormat>(f)}, o);
                    const bool packs = c == tif::Compression::Lzw || c == tif::Compression::Deflate;
                    if (p != tif::Predictor::None && !packs) {
                        assert(!added && added.error().code == std::errc::invalid_argument);
                        continue;
                    }
                    assert(added);
                    auto file = writer->finish();
                    assert(file && !writer->finish());
                    assert(*file == writeRaw(tmp, kind == tif::Kind::BigTiff ? "w8" : "w", tight, w, h, f + 1,
                                             static_cast<int>(c), static_cast<int>(p)));
                    auto reader = tif::Reader::fromMemory(std::move(*file));
                    assert(reader);
                    const auto back = reader->template read<T>();
                    assert(back && back->samples == tight && back->channels == f + 1);
                    assert(!reader->template read<std::int8_t>());
                    assert(!reader->info(1) && reader->info()->text.software == "test");
                }
}

// Strips and tiles, chunky and planar, both byte orders: read() gives the samples that went in.
void compareLayouts(const fs::path& tmp)
{
    const std::uint32_t w = 50, h = 37;
    std::vector<std::uint16_t> v;
    for (std::uint32_t i = 0; i < w * h * 3; ++i)
        v.push_back(static_cast<std::uint16_t>(i * 13));
    for (const char* mode : {"wl", "wb", "wb8"})
        for (const bool planar : {false, true})
            for (const bool tiled : {false, true}) {
                {
                    Raw raw(tmp, mode);
                    TIFF* const t = raw.t;
                    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, w);
                    TIFFSetField(t, TIFFTAG_IMAGELENGTH, h);
                    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 16);
                    TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3);
                    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
                    TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
                    TIFFSetField(t, TIFFTAG_PLANARCONFIG, planar ? PLANARCONFIG_SEPARATE : PLANARCONFIG_CONTIG);
                    const std::uint32_t bw = tiled ? 16 : w, bh = tiled ? 32 : 10;
                    if (tiled) {
                        TIFFSetField(t, TIFFTAG_TILEWIDTH, bw);
                        TIFFSetField(t, TIFFTAG_TILELENGTH, bh);
                    } else {
                        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, bh);
                    }
                    const std::uint32_t inBlock = planar ? 1 : 3;
                    for (std::uint32_t s = 0; s < (planar ? 3u : 1u); ++s)
                        for (std::uint32_t y = 0; y < h; y += bh)
                            for (std::uint32_t x = 0; x < w; x += bw) {
                                const std::uint32_t rows = tiled ? bh : std::min<std::uint32_t>(bh, h - y);
                                std::vector<std::uint16_t> block(std::size_t{bw} * rows * inBlock);
                                for (std::uint32_t r = 0; r < rows && y + r < h; ++r)
                                    for (std::uint32_t c = 0; c < bw && x + c < w; ++c)
                                        for (std::uint32_t k = 0; k < inBlock; ++k)
                                            block[(std::size_t{r} * bw + c) * inBlock + k] =
                                                v[(std::size_t{y + r} * w + x + c) * 3 + s + k];
                                const auto size = static_cast<tmsize_t>(block.size() * 2);
                                const auto sample = static_cast<std::uint16_t>(s);
                                assert((tiled ? TIFFWriteTile(t, block.data(), x, y, 0, sample)
                                              : TIFFWriteEncodedStrip(t, TIFFComputeStrip(t, y, sample), block.data(), size)) == size);
                            }
                    assert(TIFFWriteDirectory(t) && raw.log.first.empty());
                }
                auto r = tif::Reader::fromFile(tmp);
                assert(r && r->info()->planar == planar && r->info()->tiled == tiled);
                const auto back = r->read<std::uint16_t>();
                assert(back && back->samples == v);
                assert(compareRgba(tmp) == 1);
            }
}

template <class T>
Bytes pack(const std::vector<T>& v)
{
    const auto* const p = reinterpret_cast<const std::uint8_t*>(v.data());
    return Bytes(p, p + v.size() * sizeof(T));
}

// A page of one strip or one row of tiles, as the raw API writes it.
struct Page {
    std::uint32_t w, h;
    int bits, samples, photometric;
    int planar = PLANARCONFIG_CONTIG, compression = COMPRESSION_NONE, format = SAMPLEFORMAT_UINT, alpha = 0, orientation = 1;
    std::uint32_t tile = 0; // its width and height
    int subsampling = 0;
};
void writePage(const fs::path& path, const Page& p, std::vector<Bytes> blocks, const char* mode = "w")
{
    Raw raw(path, mode);
    TIFF* const t = raw.t;
    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, p.w);
    TIFFSetField(t, TIFFTAG_IMAGELENGTH, p.h);
    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, p.bits);
    TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, p.samples);
    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, p.photometric);
    TIFFSetField(t, TIFFTAG_PLANARCONFIG, p.planar);
    TIFFSetField(t, TIFFTAG_COMPRESSION, p.compression);
    TIFFSetField(t, TIFFTAG_SAMPLEFORMAT, p.format);
    TIFFSetField(t, TIFFTAG_ORIENTATION, p.orientation);
    const std::uint16_t alpha = static_cast<std::uint16_t>(p.alpha);
    if (p.alpha)
        TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &alpha);
    if (p.subsampling)
        TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, p.subsampling, p.subsampling);
    if (p.tile) {
        TIFFSetField(t, TIFFTAG_TILEWIDTH, p.tile);
        TIFFSetField(t, TIFFTAG_TILELENGTH, p.tile);
    } else {
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, p.h);
    }
    std::uint32_t index = 0;
    for (Bytes& b : blocks) {
        const auto size = static_cast<tmsize_t>(b.size());
        assert((p.tile ? TIFFWriteEncodedTile(t, index, b.data(), size) : TIFFWriteEncodedStrip(t, index, b.data(), size)) == size);
        ++index;
    }
    assert(TIFFWriteDirectory(t) && raw.log.first.empty());
}

std::vector<std::uint32_t> rawRgba(const fs::path& path, std::uint32_t w, std::uint32_t h, const char* mode = "r")
{
    Raw raw(path, mode);
    std::vector<std::uint32_t> pixels(std::size_t{w} * h);
    assert(TIFFReadRGBAImageOriented(raw.t, w, h, pixels.data(), ORIENTATION_TOPLEFT, 1) && raw.log.first.empty());
    return pixels;
}

// Every sample type and codec, as the raw API writes them.
template <class T>
void compareType(const fs::path& tmp)
{
    std::vector<T> v;
    for (int i = 0; i < 30 * 20; ++i)
        v.push_back(static_cast<T>(i * 7919 - 90000));
    for (const int c : {COMPRESSION_NONE, COMPRESSION_LZW, COMPRESSION_ADOBE_DEFLATE, COMPRESSION_DEFLATE, COMPRESSION_PACKBITS}) {
        Page p{30, 20, sizeof(T) * 8, 1, PHOTOMETRIC_MINISBLACK};
        p.compression = c;
        p.format = static_cast<int>(tif::detail::formatOf<T>);
        writePage(tmp, p, {pack(v)});
        assert(compareSamples<T>(tmp));
        auto r = tif::Reader::fromFile(tmp);
        assert(r->read<T>()->samples == v && static_cast<int>(r->info()->compression) == c && r->warnings().empty());
    }
}

// Gray with alpha: every orientation, and the 16 bits where C drops the alpha.
void compareGrayAlpha(const fs::path& tmp)
{
    Bytes v;
    std::vector<std::uint16_t> wide;
    for (int i = 0; i < 5 * 3 * 2; ++i) {
        v.push_back(static_cast<std::uint8_t>(i * 8));
        wide.push_back(static_cast<std::uint16_t>(i * 8 * 257));
    }
    for (const int photometric : {PHOTOMETRIC_MINISBLACK, PHOTOMETRIC_MINISWHITE})
        for (const int alpha : {0, EXTRASAMPLE_ASSOCALPHA, EXTRASAMPLE_UNASSALPHA})
            for (int orientation = 1; orientation <= 8; ++orientation) {
                Page p{5, 3, 8, 2, photometric};
                p.alpha = alpha;
                p.orientation = orientation;
                writePage(tmp, p, {v});
                assert(compareRgba(tmp) == 1);
                const auto narrow = tif::Reader::fromFile(tmp)->readRgba();
                p.bits = 16;
                writePage(tmp, p, {pack(wide)});
                auto r = tif::Reader::fromFile(tmp);
                assert(r->readRgba()->pixels == narrow->pixels);
                const auto turned = [](const std::string& w) { return w.find("90 degrees") != std::string::npos; };
                assert(std::any_of(r->warnings().begin(), r->warnings().end(), turned) == (orientation > 4));
                const auto raw = rawRgba(tmp, 5, 3);
                assert(TIFFGetA(raw[0]) == 255 && TIFFGetA(raw[14]) == 255);
            }
    // What the Writer writes
    auto w = tif::Writer::toMemory();
    const std::vector<std::uint16_t> two{200 * 257, 100 * 257, 50 * 257, 0};
    assert(w->add(tif::ImageView16{two, 2, 1, 4, tif::PixelFormat::GrayAlpha}));
    assert((tif::Reader::fromMemory(*w->finish())->readRgba()->pixels == Bytes{78, 78, 78, 100, 0, 0, 0, 0}));
}

// Layouts that C reads into wrong pixels and calls it OK: an error here, and the nearest good layout still works.
void wrongInC(const fs::path& tmp)
{
    const auto refused = [&] {
        auto r = tif::Reader::fromFile(tmp);
        const auto image = r->readRgba();
        return !image && image.error().code == errc::unsupported && !image.error().message.empty();
    };
    // Tiles of gray with two more channels, the last column cut
    for (const std::uint32_t w : {20u, 32u}) {
        Bytes tile;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                tile.insert(tile.end(), {static_cast<std::uint8_t>(y * 10), 1, 2});
        Page p{w, 16, 8, 3, PHOTOMETRIC_MINISBLACK};
        p.tile = 16;
        p.compression = COMPRESSION_LZW;
        writePage(tmp, p, {tile, tile});
        const auto raw = rawRgba(tmp, w, 16);
        assert((TIFFGetR(raw[w * 2 - 1]) == 10) == (w == 32));
        assert(w == 32 ? compareRgba(tmp) == 1 : refused());
        assert(tif::Reader::fromFile(tmp)->read<std::uint8_t>()->samples[(w * 2 - 1) * 3] == 10);
    }
    // White is zero, in planes
    {
        Page p{1, 1, 8, 3, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_SEPARATE};
        writePage(tmp, p, {{200}, {1}, {2}});
        assert(TIFFGetR(rawRgba(tmp, 1, 1)[0]) == 200 && refused());
    }
    // YCbCr with one Cb and Cr for 4x4 pixels, an odd and an even count of them
    for (const std::uint32_t blocks : {1u, 2u}) {
        Bytes strip;
        for (std::uint32_t b = 0; b < blocks; ++b) {
            strip.insert(strip.end(), 16, 128);
            strip.insert(strip.end(), {128, 128}); // gray
        }
        Page p{blocks * 4, 4, 8, 3, PHOTOMETRIC_YCBCR};
        p.compression = COMPRESSION_LZW;
        p.subsampling = 4;
        writePage(tmp, p, {strip});
        assert((TIFFGetR(rawRgba(tmp, blocks * 4, 4)[0]) == 128) == (blocks == 2));
        assert(blocks == 2 ? compareRgba(tmp) == 1 : refused());
    }
    // Fix 7
    {
        Page p{16, 16, 8, 1, PHOTOMETRIC_MINISBLACK};
        p.tile = 16;
        writePage(tmp, p, {Bytes(256, 77)});
        assert(TIFFGetR(rawRgba(tmp, 16, 16)[255]) == 77);
        auto r = tif::Reader::fromFile(tmp);
        assert(r->readRgba() && r->read<std::uint8_t>() && r->readRgba()->pixels[0] == 77);
    }
    // An alpha that is not in the picture is a warning
    {
        Page p{1, 1, 8, 5, PHOTOMETRIC_SEPARATED};
        p.alpha = EXTRASAMPLE_UNASSALPHA;
        writePage(tmp, p, {{0, 0, 0, 0, 9}});
        auto r = tif::Reader::fromFile(tmp);
        assert(r->warnings().empty() && (r->readRgba()->pixels == Bytes{255, 255, 255, 255}) && r->warnings().size() == 1);
    }
}

// The value of a tag in one directory of a classic little-endian file.
std::uint8_t* entry(Bytes& b, int tag, int page = 0)
{
    const auto at = [&](std::size_t i, int n) {
        std::size_t v = 0;
        while (n--)
            v = v << 8 | b.at(i + static_cast<std::size_t>(n));
        return v;
    };
    std::size_t ifd = at(4, 4);
    for (; page > 0; --page)
        ifd = at(ifd + 2 + at(ifd, 2) * 12, 4);
    for (std::size_t e = ifd + 2; e < ifd + 2 + at(ifd, 2) * 12; e += 12)
        if (at(e, 2) == static_cast<std::size_t>(tag))
            return &b[e + 8];
    assert(!"no such tag");
    return nullptr;
}
void set(Bytes& b, int tag, std::uint32_t v)
{
    std::uint8_t* const p = entry(b, tag);
    p[-6] = 4; // the type: LONG
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}

// Small files of every codec: cut at every byte, every byte damaged, every tag with bad values.
void badFiles(const fs::path& tmp)
{
    Bytes v;
    for (int i = 0; i < 13 * 11 * 3; ++i)
        v.push_back(static_cast<std::uint8_t>(i * i / 50));
    const tif::ImageView view{v, 13, 11, 39, tif::PixelFormat::RGB};
    for (const auto c : {tif::Compression::None, tif::Compression::Lzw, tif::Compression::Deflate, tif::Compression::PackBits})
        for (const auto kind : {tif::Kind::Classic, tif::Kind::BigTiff}) {
            auto w = tif::Writer::toMemory(kind);
            tif::WriteOptions o;
            o.compression = c;
            assert(w->add(view, o));
            const Bytes whole = *w->finish();
            const auto rgba = tif::Reader::fromMemory(whole)->readRgba();
            for (std::size_t n = 0; n < whole.size(); ++n) {
                auto r = tif::Reader::fromMemory(tif::Input(whole.data(), n));
                if (!r) {
                    assert(r.error().code == (n < 2 ? errc::not_tiff : errc::corrupt));
                    continue;
                }
                const auto samples = r->read<std::uint8_t>();
                assert(!samples || samples->samples == v);
                const auto image = r->readRgba();
                assert(!image || image->pixels == rgba->pixels);
            }
            int good = 0;
            for (std::size_t n = 0; n < whole.size(); n += 3) {
                Bytes bad = whole;
                bad[n] ^= 0x55;
                spill(tmp, bad);
                good += compareSamples<std::uint8_t>(tmp);
                compareRgba(tmp, true);
            }
            assert(good > 0);
            if (kind == tif::Kind::BigTiff)
                continue;
            for (const int tag : {TIFFTAG_IMAGEWIDTH, TIFFTAG_IMAGELENGTH, TIFFTAG_BITSPERSAMPLE, TIFFTAG_COMPRESSION,
                                  TIFFTAG_PHOTOMETRIC, TIFFTAG_STRIPOFFSETS, TIFFTAG_SAMPLESPERPIXEL, TIFFTAG_ROWSPERSTRIP,
                                  TIFFTAG_STRIPBYTECOUNTS, TIFFTAG_PLANARCONFIG, TIFFTAG_SAMPLEFORMAT})
                for (const std::uint32_t x : {0u, 1u, 2u, 3u, 6u, 12u, 14u, 255u, 65535u, 65536u, 0x7fffffffu, 0x80000000u, 0xffffffffu}) {
                    Bytes bad = whole;
                    set(bad, tag, x);
                    spill(tmp, bad);
                    compareSamples<std::uint8_t>(tmp);
                    compareRgba(tmp, true);
                }
            if (c == tif::Compression::None) { // one row more than there is, in a second strip that is not in the list
                Bytes bad = whole;
                set(bad, TIFFTAG_IMAGELENGTH, 12);
                spill(tmp, bad);
                assert(TIFFGetR(rawRgba(tmp, 13, 12, "rm")[13 * 11]) == 'I'); // fix 6: the start of the file as a pixel
                auto r = tif::Reader::fromMemory(bad);
                assert(r->readRgba().error().code == errc::corrupt && r->read<std::uint8_t>().error().code == errc::corrupt);
            }
            { // A tag with no values: libtiff calls it out of memory
                Bytes bad = whole;
                entry(bad, TIFFTAG_SAMPLEFORMAT)[-4] = 0;
                assert(tif::Reader::fromMemory(bad)->info().error().code == errc::corrupt);
            }
            for (const int tag : {TIFFTAG_IMAGEWIDTH, TIFFTAG_IMAGELENGTH})
                for (const std::uint32_t x : {0u, 0x20000000u, 0xffffffffu}) {
                    Bytes bad = whole;
                    set(bad, tag, x);
                    auto r = tif::Reader::fromMemory(bad);
                    const auto code = !r ? r.error().code : r->readRgba().error().code;
                    assert(code == errc::corrupt || code == errc::too_large);
                }
            { // 300 MB of pixels in a file of a few hundred bytes: refused before they are allocated
                Bytes bad = whole;
                set(bad, TIFFTAG_IMAGEWIDTH, 10000);
                set(bad, TIFFTAG_IMAGELENGTH, 10000);
                set(bad, TIFFTAG_ROWSPERSTRIP, 10000);
                auto r = tif::Reader::fromMemory(bad);
                for (const tif::Error& e : {r->readRgba().error(), r->read<std::uint8_t>().error()})
                    assert(e.code == errc::corrupt && e.message.rfind("the file is too small", 0) == 0);
            }
            for (const int codec : {COMPRESSION_JPEG, COMPRESSION_ZSTD, COMPRESSION_WEBP, COMPRESSION_LZMA, COMPRESSION_SGILOG, 12345}) {
                Bytes bad = whole;
                set(bad, TIFFTAG_COMPRESSION, static_cast<std::uint32_t>(codec));
                auto r = tif::Reader::fromMemory(bad);
                assert(r && static_cast<int>(r->info()->compression) == codec);
                for (const tif::Error& e : {r->readRgba().error(), r->read<std::uint8_t>().error()})
                    assert(e.code == errc::unsupported && e.message.find(std::to_string(codec)) != std::string::npos);
            }
        }
}

// Fax data with fewer rows than the page says: C may call it OK, but never without a warning.
void shortFax(const fs::path& tmp)
{
    Bytes rows;
    for (int i = 0; i < 32; ++i)
        rows.push_back(static_cast<std::uint8_t>(i * 37));
    for (const int c : {COMPRESSION_CCITTRLE, COMPRESSION_CCITTFAX3, COMPRESSION_CCITTFAX4}) {
        Page p{64, 4, 1, 1, PHOTOMETRIC_MINISWHITE};
        p.compression = c;
        writePage(tmp, p, {rows});
        Bytes file = slurp(tmp);
        auto r = tif::Reader::fromMemory(file);
        assert(r->readRgba() && r->warnings().empty() && compareRgba(tmp) == 1);
        set(file, TIFFTAG_IMAGELENGTH, 8);
        set(file, TIFFTAG_ROWSPERSTRIP, 8);
        r = tif::Reader::fromMemory(file);
        assert(!r->readRgba() || !r->warnings().empty());
    }
}

// Good pages that pack better than the ratio libtiff knows for the codec, or hold fewer samples than they say.
void packedWell(const fs::path& tmp)
{
    {
        Raw raw(tmp, "w");
        TIFFSetField(raw.t, TIFFTAG_IMAGEWIDTH, 16000);
        TIFFSetField(raw.t, TIFFTAG_IMAGELENGTH, 400);
        TIFFSetField(raw.t, TIFFTAG_BITSPERSAMPLE, 1);
        TIFFSetField(raw.t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
        TIFFSetField(raw.t, TIFFTAG_COMPRESSION, COMPRESSION_CCITTFAX3);
        TIFFSetField(raw.t, TIFFTAG_GROUP3OPTIONS, GROUP3OPT_2DENCODING);
        TIFFSetField(raw.t, TIFFTAG_ROWSPERSTRIP, 400);
        Bytes blank(16000 / 8 * 400);
        assert(TIFFWriteEncodedStrip(raw.t, 0, blank.data(), static_cast<tmsize_t>(blank.size())) > 0 && TIFFWriteDirectory(raw.t));
    }
    assert(fs::file_size(tmp) * 250 < 16000 / 8 * 400 && compareRgba(tmp) == 1);

    Page p{64, 64, 8, 3, PHOTOMETRIC_YCBCR};
    p.subsampling = 4;
    writePage(tmp, p, {Bytes(16 * 16 * 18, 128)});
    assert(compareRgba(tmp) == 1);
}

// What a Reader remembers between the calls: the page, the buffers, the error of the disk.
void readerState(const fs::path& tmp)
{
    // An uncompressed tile, then LZW: libtiff has its own buffer back
    Page tiled{16, 16, 8, 1, PHOTOMETRIC_MINISBLACK}, packed{40, 10, 8, 1, PHOTOMETRIC_MINISBLACK};
    tiled.tile = 16;
    packed.compression = COMPRESSION_LZW;
    Bytes noise;
    for (int i = 0; i < 400; ++i)
        noise.push_back(static_cast<std::uint8_t>(i * i / 7));
    writePage(tmp, tiled, {Bytes(256, 77)});
    writePage(tmp, packed, {noise}, "a");
    auto r = tif::Reader::fromFile(tmp);
    assert(r->readRgba(0) && r->readRgba(1) && r->read<std::uint8_t>(1)->samples == noise && r->readRgba(0)->pixels[0] == 77);

    // Assigned over: the page number comes along
    auto other = tif::Reader::fromFile(tmp);
    assert(r->info(0) && other->info(1));
    *r = std::move(*other);
    assert(r->info(0)->width == 16 && r->info(1)->width == 40);

    // After a bad page the one before it is loaded again
    const Bytes gray{1, 2, 3};
    auto w = tif::Writer::toMemory();
    assert(w->add(tif::ImageView{gray, 3, 1, 3, tif::PixelFormat::Gray}) && w->add(tif::ImageView{gray, 2, 1, 2, tif::PixelFormat::Gray}));
    Bytes file = *w->finish();
    entry(file, TIFFTAG_STRIPOFFSETS, 1)[-7] = 0xff; // another tag
    r = tif::Reader::fromMemory(file);
    assert(r->info(0) && !r->info(1) && r->info(0)->width == 3 && r->read<std::uint8_t>(0)->samples == gray);

    // One sample in "planes" is not planar
    Page plane{3, 1, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_SEPARATE};
    writePage(tmp, plane, {gray});
    r = tif::Reader::fromFile(tmp);
    assert(!r->info()->planar && r->read<std::uint8_t>()->samples == gray && compareRgba(tmp) == 1);

    // The file gets shorter while it is open: an error of the disk, not of the data
    Page big{400, 250, 8, 1, PHOTOMETRIC_MINISBLACK};
    writePage(tmp, big, {Bytes(100000, 5)});
    r = tif::Reader::fromFile(tmp);
    fs::resize_file(tmp, 5000);
    assert(r->info().error().code == std::errc::io_error);
}

// Every field of Info and every option, against the raw API.
void compareInfo(const fs::path& tmp)
{
    const Bytes b{1, 2, 3, 4};
    tif::WriteOptions o;
    o.xResolution = 300;
    o.yResolution = 72.5f;
    o.resolutionUnit = tif::ResolutionUnit::Centimeter;
    o.text = {"opis: \xc5\xbc\xc3\xb3\xc5\x82w " + std::string(2000, 'x'), "tif::Writer", "2026:12:27 01:02:03"};
    {
        auto w = tif::Writer::toFile(tmp);
        assert(w->add(tif::ImageView{b, 1, 1, 4, tif::PixelFormat::RGBA}, o) && w->finish()->empty());
    }
    Raw raw(tmp, "r");
    const auto i = tif::Reader::fromFile(tmp)->info();
    std::uint16_t number = 0;
    float real = 0;
    char* text = nullptr;
    const auto is = [&](int tag, int v) { return TIFFGetField(raw.t, tag, &number) && number == v; };
    assert(is(TIFFTAG_BITSPERSAMPLE, i->bitsPerSample) && is(TIFFTAG_SAMPLESPERPIXEL, i->samplesPerPixel));
    assert(is(TIFFTAG_PHOTOMETRIC, i->photometric) && is(TIFFTAG_COMPRESSION, static_cast<int>(i->compression)));
    assert(is(TIFFTAG_ORIENTATION, i->orientation) && is(TIFFTAG_SAMPLEFORMAT, static_cast<int>(i->sampleFormat)));
    assert(is(TIFFTAG_RESOLUTIONUNIT, static_cast<int>(i->resolutionUnit)));
    assert(TIFFGetField(raw.t, TIFFTAG_XRESOLUTION, &real) && real == i->xResolution && real == o.xResolution);
    assert(TIFFGetField(raw.t, TIFFTAG_YRESOLUTION, &real) && real == i->yResolution && real == o.yResolution);
    assert(TIFFGetField(raw.t, TIFFTAG_IMAGEDESCRIPTION, &text) && i->text.description == text && text == o.text.description);
    assert(TIFFGetField(raw.t, TIFFTAG_SOFTWARE, &text) && i->text.software == text && text == o.text.software);
    assert(TIFFGetField(raw.t, TIFFTAG_DATETIME, &text) && i->text.dateTime == text && text == o.text.dateTime);
    assert(i->alpha == tif::Alpha::Straight && !i->planar && !i->tiled && i->width == 1 && i->height == 1);

    // One resolution is for both
    for (const bool x : {true, false}) {
        tif::WriteOptions one;
        (x ? one.xResolution : one.yResolution) = 300;
        auto half = tif::Writer::toMemory();
        assert(half->add(tif::ImageView{b, 1, 1, 1, tif::PixelFormat::Gray}, one));
        const auto both = tif::Reader::fromMemory(*half->finish())->info();
        assert(both->xResolution == 300 && both->yResolution == 300);
    }

    // No options: no tags
    auto w = tif::Writer::toMemory();
    assert(w->add(tif::ImageView{b, 4, 1, 4, tif::PixelFormat::Gray}));
    const auto plain = tif::Reader::fromMemory(*w->finish())->info();
    assert(plain->xResolution == 0 && plain->text.description.empty() && plain->text.dateTime.empty() && plain->alpha == tif::Alpha::None);

    // Options that C would cut, clamp or write as something else
    w = tif::Writer::toMemory();
    const auto bad = [&](auto change) {
        tif::WriteOptions x;
        change(x);
        const auto e = w->add(tif::ImageView{b, 1, 1, 4, tif::PixelFormat::RGBA}, x);
        return !e && e.error().code == std::errc::invalid_argument && !e.error().message.empty();
    };
    for (const float f : {-1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(), 5e9f, 1e-20f}) {
        assert(bad([f](auto& x) { x.xResolution = f; }));
        assert(bad([f](auto& x) { x.yResolution = f; }));
    }
    assert(bad([](auto& x) { x.text.description = std::string("a\0b", 3); }));
    assert(bad([](auto& x) { x.text.dateTime = "yesterday"; }));
    assert(bad([](auto& x) { x.compression = tif::Compression::CcittFax4; }));
    assert(bad([](auto& x) { x.compression = static_cast<tif::Compression>(7); }));
    assert(bad([](auto& x) { x.predictor = tif::Predictor::FloatingPoint; }));
    assert(bad([](auto& x) { x.resolutionUnit = static_cast<tif::ResolutionUnit>(9), x.xResolution = 1; }));
    assert(w->add(tif::ImageView{b, 1, 1, 4, tif::PixelFormat::RGBA})); // none of them broke the file
    assert(tif::Reader::fromMemory(*w->finish())->pageCount() == 1u);
}

// The text of the C library decides about the code.
tif::Error onError(const char* format, ...)
{
    tif::detail::Stream s;
    va_list args;
    va_start(args, format);
    tif::detail::onError(nullptr, &s, "", format, args);
    va_end(args);
    const tif::Result<void> r = s.error();
    return r.error();
}

int main()
{
#ifdef _MSC_VER // a failed assert must end the test, not open a window
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    const fs::path tmp = "tiff_test_tmp.tif";

    int good = 0;
    for (const auto& e : fs::directory_iterator(IMAGES))
        if (e.path().extension() == ".tif" || e.path().extension() == ".tiff") {
            std::printf("%s\n", e.path().filename().string().c_str());
            std::fflush(stdout);
            good += compareRgba(e.path());
        }
    assert(good >= 15);

    compareWrite<std::uint8_t>(tmp, tif::Predictor::Horizontal);
    compareWrite<std::uint16_t>(tmp, tif::Predictor::Horizontal);
    compareWrite<float>(tmp, tif::Predictor::FloatingPoint);

    compareLayouts(tmp);
    compareType<std::uint8_t>(tmp);
    compareType<std::int8_t>(tmp);
    compareType<std::uint16_t>(tmp);
    compareType<std::int16_t>(tmp);
    compareType<std::uint32_t>(tmp);
    compareType<std::int32_t>(tmp);
    compareType<float>(tmp);
    compareGrayAlpha(tmp);
    wrongInC(tmp);
    badFiles(tmp);
    compareInfo(tmp);
    shortFax(tmp);
    packedWell(tmp);
    readerState(tmp);

    // Loops
    for (const char* name : {"test_ifd_loop_to_first.tif", "test_ifd_loop_to_self.tif"}) {
        auto r = tif::Reader::fromFile(fs::path(IMAGES) / name);
        assert(r);
        const auto n = r->pageCount();
        assert(!n && n.error().code == errc::corrupt && !n.error().message.empty());
    }
    assert(tif::Reader::fromFile(fs::path(IMAGES) / "test_two_ifds.tif")->pageCount() == 2u);

    // Not a TIFF
    for (const Bytes& b : {Bytes{}, Bytes{'I'}, Bytes{0x89, 'P', 'N', 'G', 13, 10, 26, 10}}) {
        const auto r = tif::Reader::fromMemory(b);
        assert(!r && r.error().code == errc::not_tiff && !r.error().message.empty());
    }
    assert(tif::Reader::fromFile("no such file.tif").error().code == std::errc::no_such_file_or_directory);

    // Cut at every byte: an error or, in the padding of the end, the same picture. Never a silent change.
    const Bytes whole = slurp(fs::path(IMAGES) / "rgb-3c-8b.tiff");
    const auto picture = tif::Reader::fromMemory(whole)->readRgba();
    assert(picture);
    for (std::size_t n = 0; n < whole.size(); n += n < 600 || n + 600 > whole.size() ? 1 : 97) {
        auto r = tif::Reader::fromMemory(tif::Input(whole.data(), n));
        if (!r)
            continue;
        const auto image = r->readRgba();
        assert(!image || image->pixels == picture->pixels);
    }

    // Limits
    {
        auto r = tif::Reader::fromMemory(whole, picture->pixels.size());
        assert(r && r->readRgba());
        r = tif::Reader::fromMemory(whole, picture->pixels.size() - 1);
        assert(r && r->readRgba().error().code == errc::too_large);

        // libtiff's own memory: here one strip as big as the picture, the packed data and the tables of LZW
        Page p{400, 250, 8, 4, PHOTOMETRIC_RGB};
        p.compression = COMPRESSION_LZW;
        writePage(tmp, p, {Bytes(400000, 5)});
        assert(tif::Reader::fromFile(tmp, 600000)->readRgba());
        const auto e = tif::Reader::fromFile(tmp, 400000)->readRgba();
        assert(!e && e.error().code == errc::too_large && e.error().message.find("limit") != std::string::npos);
        for (const std::size_t none : {0, 1, 100})
            assert(tif::Reader::fromFile(tmp, none).error().code == errc::too_large);
        assert(onError("No space for %s", "x").code == std::errc::not_enough_memory && onError("Out of memory").message == "Out of memory");
        assert(onError("Bad code").code == errc::corrupt && onError("Out of memory reading of \"%s\"", "x").code == errc::corrupt);
    }

    // Damaged bytes: C and the wrapper agree on every one of them (compareRgba asserts it).
    for (std::size_t n = 0; n < whole.size(); n += n < 8 || n + 300 > whole.size() ? 1 : 997) {
        Bytes bad = whole;
        bad[n] ^= 0xff;
        spill(tmp, bad);
        compareRgba(tmp, true);
    }

    // Pages of different kinds in one file, and a path with Polish letters
    {
        const fs::path path = L"za\u017c\u00f3\u0142\u0107.tif";
        const std::vector<float> f{0.5f, -1.0f, 3e9f, 0.0f};
        const Bytes b{1, 2, 3, 4, 5, 6};
        auto w = tif::Writer::toFile(path);
        assert(w && w->add(tif::ImageViewF{f, 2, 2, 2, tif::PixelFormat::Gray}) &&
               w->add(tif::ImageView{b, 1, 2, 3, tif::PixelFormat::RGB}));
        assert(w->finish());
        {
            auto r = tif::Reader::fromFile(path);
            assert(r && r->pageCount() == 2u);
            assert(r->read<std::uint8_t>(1)->samples == b && r->read<float>(0)->samples == f);
            assert(r->info(2).error().code == std::errc::invalid_argument && r->info(1)->width == 1);
        }
        assert(fs::remove(path));
    }

    // Bad views and an empty file
    {
        const Bytes b(12);
        auto w = tif::Writer::toMemory();
        const auto gray = tif::PixelFormat::Gray;
        for (const auto& v : {tif::ImageView{b, 0, 1, 1, gray}, tif::ImageView{b, 1, 0, 1, gray}, tif::ImageView{b, 4, 3, 3, gray},
                              tif::ImageView{b, 4, 4, 4, gray}, tif::ImageView{b, UINT32_MAX, UINT32_MAX, SIZE_MAX, gray}})
            assert(w->add(v).error().code == std::errc::invalid_argument);
        assert(!w->finish());
    }

    // A write that fails: a full disk on Linux, a locked file on Windows
    {
        const Bytes b(1 << 20, 7);
        tif::WriteOptions none;
        none.compression = tif::Compression::None;
#ifdef _WIN32
        auto w = tif::Writer::toFile(tmp), broken = tif::Writer::toFile(tmp);
        std::FILE* const other = _fsopen("tiff_test_tmp.tif", "r+b", _SH_DENYNO);
        assert(w && other && _locking(_fileno(other), _LK_NBLCK, 0x7fffffff) == 0);
#else
        auto w = tif::Writer::toFile("/dev/full"), broken = tif::Writer::toFile("/dev/full");
        assert(w);
#endif
        const auto added = w->add(tif::ImageView{b, 1024, 1024, 1024, tif::PixelFormat::Gray}, none);
        const auto done = w->finish();
        assert(!added && !done && added.error().code == done.error().code);
        // Assigned over: closing it tries to write once more, to a stream that must still be there (for the sanitizers)
        assert(!broken->add(tif::ImageView{b, 1024, 1024, 1024, tif::PixelFormat::Gray}, none));
        *broken = std::move(*tif::Writer::toMemory());
        assert(broken->add(tif::ImageView{b, 1, 1, 1, tif::PixelFormat::Gray}) && broken->finish());
#ifdef _WIN32
        assert(!done && done.error().code == std::errc::permission_denied);
        std::fclose(other);
        // Locked only after the last page: the end of the file is still in the buffer, so only closing it can fail
        w = tif::Writer::toFile(tmp);
        assert(w->add(tif::ImageView{b, 1, 1, 1, tif::PixelFormat::Gray}, none));
        std::FILE* const late = _fsopen("tiff_test_tmp.tif", "r+b", _SH_DENYNO);
        assert(late && _locking(_fileno(late), _LK_NBLCK, 0x7fffffff) == 0);
        assert(w->finish().error().code == std::errc::permission_denied);
        std::fclose(late);
#else
        assert(!done && done.error().code == std::errc::no_space_on_device);
#endif
    }

    // Moves
    {
        auto a = tif::Reader::fromMemory(whole);
        tif::Reader b = std::move(*a);
        assert(!a->info() && b.info());
        tif::Reader& self = b;
        b = std::move(self);
        assert(b.readRgba()->pixels == picture->pixels);
        assert(!a->pageCount() && !a->readRgba() && !a->read<std::uint8_t>() && a->warnings().empty());

        const Bytes gray{1, 2};
        const tif::ImageView one{gray, 1, 1, 1, tif::PixelFormat::Gray}, two{gray, 2, 1, 2, tif::PixelFormat::Gray};
        auto w = tif::Writer::toMemory();
        assert(w->add(one));
        tif::Writer moved = std::move(*w);
        assert(!w->add(one) && !w->finish() && moved.add(two));
        tif::Writer& same = moved;
        moved = std::move(same);
        auto file = moved.finish();
        assert(file && tif::Reader::fromMemory(std::move(*file))->pageCount() == 2u && !moved.add(one));
        auto open = tif::Writer::toFile(tmp); // assigned over: the old file is closed with what it has
        assert(open->add(two));
        *open = std::move(*tif::Writer::toMemory());
        assert(tif::Reader::fromFile(tmp)->info()->width == 2 && open->add(one) && open->finish());
    }

    // A bad page does not spoil the others, and warnings are kept
    {
        const Bytes gray{1, 2};
        auto w = tif::Writer::toMemory();
        for (int i = 0; i < 3; ++i)
            assert(w->add(tif::ImageView{gray, 2, 1, 2, tif::PixelFormat::Gray}));
        Bytes file = *w->finish();
        set(file, TIFFTAG_COMPRESSION, 12345);
        set(file, TIFFTAG_ROWSPERSTRIP, 0);
        auto r = tif::Reader::fromMemory(file);
        assert(r && r->info().error().code == errc::corrupt && r->pageCount() == 3u);
        assert(!r->readRgba(0) && r->read<std::uint8_t>(2)->samples == gray && !r->read<std::uint8_t>(0));
        assert(r->read<std::uint8_t>(1)->samples == gray);
        set(file, TIFFTAG_ROWSPERSTRIP, 1);
        entry(file, TIFFTAG_ORIENTATION)[-8] = 1; // the tag is 257 now, out of order
        r = tif::Reader::fromMemory(file);
        assert(r && r->info(0) && r->warnings().size() == 1 && r->info(1) && r->info(0));
        for (int i = 0; i < 2; ++i)
            assert(r->info(UINT32_MAX).error().code == std::errc::invalid_argument && r->info(3).error().code == std::errc::invalid_argument);
        for (int i = 0; i < 300; ++i)
            (void)r->info(static_cast<std::uint32_t>(i % 2));
        assert(r->warnings().size() == 101);
    }
    assert(!tif::Writer::toFile("no such folder/a.tif"));
    fs::remove(tmp);
    std::puts("ok");
}
