#pragma once
// C++17/C++23 RAII wrapper for libtiff 4.7.2: read and write TIFF pages, in memory and in files.
//
// The namespace is tif, not tiff: tiffio.h already has a global `struct tiff`.

#include <tiffio.h>

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <share.h>
#endif

namespace tif {

// Everything up to Bytes is shared by the C++17 and C++23 variants below: one category object, so error codes
// compare equal in a program that mixes both standards.

// libtiff has no error codes, only texts: these are the wrapper's own. The text is in Error::message.
enum class errc {
    not_tiff = 1, // the data does not start like a TIFF file
    corrupt,      // anything else that libtiff refuses, also a picture that decodes only in part
    unsupported,  // a valid file, but this codec or layout is not handled
    too_large,    // over maxBytes
};

} // namespace tif

template <>
struct std::is_error_code_enum<tif::errc> : std::true_type {};

namespace tif {

inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "libtiff"; }
        std::string message(int c) const override
        {
            switch (static_cast<errc>(c)) {
            case errc::not_tiff: return "not a TIFF file";
            case errc::corrupt: return "corrupt TIFF data";
            case errc::unsupported: return "this kind of TIFF is not supported";
            case errc::too_large: return "the image needs more memory than allowed";
            }
            return "unknown error";
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    std::error_code code; // compare: e.code == tif::errc::corrupt, e.code == std::errc::no_such_file_or_directory
    std::string message;  // libtiff's own text when it gives one, else what is wrong
};

// What the samples of a pixel are, in this order.
enum class PixelFormat { Gray, GrayAlpha, RGB, RGBA };

constexpr std::size_t channels(PixelFormat f) noexcept { return static_cast<std::size_t>(f) + 1; }

// The ones built in. A file may name any other number: see Info::compression.
enum class Compression : std::uint16_t {
    None = COMPRESSION_NONE,
    CcittRle = COMPRESSION_CCITTRLE, // the three CCITT ones: 1-bit pictures, reading only
    CcittFax3 = COMPRESSION_CCITTFAX3,
    CcittFax4 = COMPRESSION_CCITTFAX4,
    Lzw = COMPRESSION_LZW,
    Deflate = COMPRESSION_ADOBE_DEFLATE,
    OldDeflate = COMPRESSION_DEFLATE, // reading only
    PackBits = COMPRESSION_PACKBITS,
};

// Stores differences between neighbours, which Lzw and Deflate pack better. FloatingPoint is for float samples.
enum class Predictor : std::uint16_t {
    None = PREDICTOR_NONE,
    Horizontal = PREDICTOR_HORIZONTAL,
    FloatingPoint = PREDICTOR_FLOATINGPOINT,
};

enum class SampleFormat : std::uint16_t {
    UInt = SAMPLEFORMAT_UINT,
    Int = SAMPLEFORMAT_INT,
    Float = SAMPLEFORMAT_IEEEFP,
    Void = SAMPLEFORMAT_VOID,
    ComplexInt = SAMPLEFORMAT_COMPLEXINT,
    ComplexFloat = SAMPLEFORMAT_COMPLEXIEEEFP,
};

// Whether the first channel after the colors is alpha, and if so, whether the colors are already multiplied by it.
enum class Alpha : std::uint16_t {
    None = EXTRASAMPLE_UNSPECIFIED,
    Premultiplied = EXTRASAMPLE_ASSOCALPHA,
    Straight = EXTRASAMPLE_UNASSALPHA,
};

enum class ResolutionUnit : std::uint16_t { None = RESUNIT_NONE, Inch = RESUNIT_INCH, Centimeter = RESUNIT_CENTIMETER };

// The text tags, as the bytes in the file; TIFF says ASCII. Empty: no such tag.
struct Text {
    std::string description;
    std::string software;
    std::string dateTime; // "2026:12:31 23:59:59"
};

struct Info {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    int bitsPerSample = 1;
    int samplesPerPixel = 1;
    Alpha alpha = Alpha::None;
    SampleFormat sampleFormat = SampleFormat::UInt;
    int photometric = 0;                       // PHOTOMETRIC_* of tiff.h; -1 when the file does not say
    Compression compression = Compression::None; // may hold a number that is not in the enum
    int orientation = ORIENTATION_TOPLEFT;     // ORIENTATION_* of tiff.h
    bool planar = false;                       // the file keeps each channel apart; read() interleaves them
    bool tiled = false;
    float xResolution = 0;                     // 0: the file does not say
    float yResolution = 0;
    ResolutionUnit resolutionUnit = ResolutionUnit::Inch;
    Text text;
};

using Bytes = std::vector<std::uint8_t>;

} // namespace tif

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace tif { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace tif { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// What the functions read: a std::string, std::string_view or literal (without the NUL at its end), a std::vector, std::array
// or span of std::uint8_t. Does not own the bytes: like a std::string_view, it is for parameters.
class Input : public span<const std::uint8_t> {
    using Span = span<const std::uint8_t>;

public:
    Input() = default;

    template <class T, std::enable_if_t<std::is_convertible_v<const T&, Span>, int> = 0>
    Input(const T& data) : Span(data)
    {
    }

    // Classes only. Not a char*: in f(p, n) the size n would be taken for the next parameter. Say
    // std::string_view(p, n).
    template <class T, std::enable_if_t<std::is_class_v<T> && !std::is_convertible_v<const T&, Span> &&
                                            std::is_convertible_v<const T&, std::string_view>, int> = 0>
    Input(const T& text)
        : Span(reinterpret_cast<const std::uint8_t*>(std::string_view(text).data()), std::string_view(text).size())
    {
    }

    // A literal or a constant array: all of it, but for one NUL at its end. A NUL inside is data.
    template <std::size_t N>
    Input(const char (&text)[N]) : Input(std::string_view(text, text[N - 1] == '\0' ? N - 1 : N))
    {
    }

    // A buffer, not text: say how much of it is data, std::string_view(buf, n).
    template <std::size_t N>
    Input(char (&)[N]) = delete;

    // {pointer, size} and {first, last}, as for a span.
    template <class It, std::enable_if_t<std::is_constructible_v<Span, It, std::size_t>, int> = 0>
    Input(It first, std::size_t size) : Span(first, size)
    {
    }
    template <class It, class End,
              std::enable_if_t<!std::is_integral_v<End> && std::is_constructible_v<Span, It, End>, int> = 0>
    Input(It first, End last) : Span(first, last)
    {
    }
};

// Pixels owned by someone else, T is std::uint8_t, std::uint16_t or float (in the machine's own byte order).
// Row y starts at pixels[y * stride]; the last row needs no padding after it.
template <class T>
struct BasicImageView {
    span<const T> pixels;
    std::uint32_t width;
    std::uint32_t height;
    std::size_t stride; // samples (not bytes) from one row to the next, at least width * channels(format)
    PixelFormat format;
};
using ImageView = BasicImageView<std::uint8_t>;
using ImageView16 = BasicImageView<std::uint16_t>;
using ImageViewF = BasicImageView<float>;

// 8-bit RGBA, top row first, no padding between the rows. The colors are premultiplied by alpha, as in libtiff.
struct Image {
    Bytes pixels;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// The samples as the file has them, interleaved: sample c of pixel (x, y) is samples[(y * width + x) * channels + c].
template <class T>
struct Raster {
    std::vector<T> samples;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    int channels = 0;
};

struct WriteOptions {
    Compression compression = Compression::Lzw; // None, Lzw, Deflate or PackBits
    Predictor predictor = Predictor::None;
    float xResolution = 0; // both 0: not written. One 0: the same as the other
    float yResolution = 0;
    ResolutionUnit resolutionUnit = ResolutionUnit::Inch;
    Text text = {};
};

enum class Kind { Classic, BigTiff }; // Classic files end at 4 GB

// The most memory one picture may take: its pixels, and separately what libtiff allocates for the open file.
inline constexpr std::size_t defaultMaxBytes = std::size_t{1} << 30;

namespace detail {

inline unexpected<Error> fail(std::error_code code) { return unexpected<Error>(Error{code, code.message()}); }
inline unexpected<Error> fail(std::error_code code, std::string why) { return unexpected<Error>(Error{code, std::move(why)}); }
inline unexpected<Error> invalid(const char* why) { return fail(std::make_error_code(std::errc::invalid_argument), why); }

struct Close {
    void operator()(std::FILE* f) const noexcept { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, Close>;

// Null with errno on an error. The path is not converted to a narrow string on Windows, so any letters work.
inline File openFile(const std::filesystem::path& path, bool write)
{
    if (path.native().find(std::filesystem::path::value_type()) != std::filesystem::path::string_type::npos) {
        errno = EINVAL; // C would stop at the NUL and open another file
        return {};
    }
#ifdef _WIN32
    return File(_wfsopen(path.c_str(), write ? L"w+b" : L"rb", _SH_DENYNO));
#else
    return File(std::fopen(path.c_str(), write ? "w+b" : "rb"));
#endif
}
inline std::error_code lastError() { return {errno ? errno : EIO, std::generic_category()}; }

inline bool seekFile(std::FILE* f, std::uint64_t pos)
{
#ifdef _WIN32
    return _fseeki64(f, static_cast<long long>(pos), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(pos), SEEK_SET) == 0;
#endif
}

// What libtiff's callbacks work on. On the heap: it must not move while a TIFF* is open.
struct Stream {
    File file;    // or, when null, bytes
    Bytes bytes;
    std::uint64_t pos = 0;
    std::uint64_t size = 0;
    std::error_code reason;            // set by a callback that knows better than libtiff's text
    std::string message;               // the errors since the last clear(), joined
    std::vector<std::string> warnings; // kept for the life of the file
    bool looped = false;               // libtiff only warns that the pages go in a circle, and ends the count there

    static constexpr std::size_t maxMessage = 1000, maxWarnings = 100; // a hostile file can make millions

    void clear()
    {
        reason.clear();
        message.clear();
    }
    bool failed() const { return reason || !message.empty(); }
    unexpected<Error> error(std::error_code otherwise = errc::corrupt) const
    {
        const std::error_code code = reason ? reason : otherwise;
        return message.empty() ? fail(code) : fail(code, message);
    }
};

// Keeps a text for the caller; the last one says that there were more.
inline void keepWarning(Stream& s, std::string_view text) noexcept
{
    try {
        if (s.warnings.size() < Stream::maxWarnings)
            s.warnings.emplace_back(text);
        else if (s.warnings.size() == Stream::maxWarnings)
            s.warnings.emplace_back("more warnings, not kept");
    } catch (...) {
        s.reason = std::make_error_code(std::errc::not_enough_memory);
    }
}

inline Stream& stream(thandle_t h) { return *static_cast<Stream*>(h); }

// Both return 1: libtiff then leaves the global handlers, which print on stderr, alone.
inline int onError(TIFF*, void* user, const char*, const char* format, va_list args) noexcept
{
    Stream& s = *static_cast<Stream*>(user);
    char text[512] = "";
    std::vsnprintf(text, sizeof text, format, args);
    try { // an exception must not go through C
        if (!s.reason && std::strstr(format, "limit defined in open options"))
            s.reason = errc::too_large;
        // A tag with no values is "Out of memory reading of" for libtiff too: a damaged file, not a lack of memory.
        const bool noValues = std::strstr(format, "Out of memory reading of") || std::strstr(text, "(0 elements");
        for (const char* memory : {"No space for", "Out of memory", "ailed to allocate memory"})
            if (!s.reason && !noValues && std::strstr(format, memory))
                s.reason = std::make_error_code(std::errc::not_enough_memory);
        if (s.message.size() < Stream::maxMessage)
            s.message += (s.message.empty() ? "" : "; ") + std::string(text[0] ? text : "unknown error");
    } catch (...) {
        s.reason = std::make_error_code(std::errc::not_enough_memory);
    }
    return 1;
}
inline int onWarning(TIFF*, void* user, const char*, const char* format, va_list args) noexcept
{
    Stream& s = *static_cast<Stream*>(user);
    char text[512] = "";
    std::vsnprintf(text, sizeof text, format, args);
    if (std::strstr(format, "IFD loop"))
        s.looped = true;
    keepWarning(s, text);
    return 1;
}

inline tmsize_t onRead(thandle_t h, void* to, tmsize_t size) noexcept
{
    Stream& s = stream(h);
    if (size <= 0 || s.pos >= s.size)
        return 0;
    auto n = static_cast<std::size_t>(std::min<std::uint64_t>(static_cast<std::uint64_t>(size), s.size - s.pos));
    if (s.file) {
        if (!seekFile(s.file.get(), s.pos)) {
            s.reason = lastError();
            return -1;
        }
        errno = 0;
        const std::size_t got = std::fread(to, 1, n, s.file.get());
        if (got != n) // the size is known, so this is no end of file
            s.reason = lastError();
        n = got;
    } else {
        std::memcpy(to, s.bytes.data() + s.pos, n);
    }
    s.pos += n;
    return static_cast<tmsize_t>(n);
}

inline tmsize_t onWrite(thandle_t h, void* from, tmsize_t size) noexcept
{
    Stream& s = stream(h);
    if (size <= 0)
        return 0;
    if (s.reason) // after a failed write nothing more goes into the file
        return -1;
    const auto n = static_cast<std::size_t>(size);
    if (s.file) {
        errno = 0;
        if (!seekFile(s.file.get(), s.pos) || std::fwrite(from, 1, n, s.file.get()) != n) {
            s.reason = lastError();
            return -1;
        }
    } else {
        try {
            if (s.pos + n > s.bytes.size())
                s.bytes.resize(static_cast<std::size_t>(s.pos + n));
        } catch (...) {
            s.reason = std::make_error_code(std::errc::not_enough_memory);
            return -1;
        }
        std::memcpy(s.bytes.data() + s.pos, from, n);
    }
    s.pos += n;
    s.size = std::max<std::uint64_t>(s.size, s.pos);
    return size;
}

inline toff_t onSeek(thandle_t h, toff_t offset, int whence) noexcept
{
    Stream& s = stream(h);
    s.pos = offset + (whence == SEEK_CUR ? s.pos : whence == SEEK_END ? s.size : 0);
    return s.pos;
}
inline toff_t onSize(thandle_t h) noexcept { return stream(h).size; }
inline int onClose(thandle_t) noexcept { return 0; } // the Stream closes the file, and checks it

struct Cleanup {
    void operator()(TIFF* t) const noexcept { TIFFClose(t); }
    void operator()(TIFFOpenOptions* o) const noexcept { TIFFOpenOptionsFree(o); }
};
using Handle = std::unique_ptr<TIFF, Cleanup>;

inline Handle open(Stream& s, const char* mode, std::size_t maxBytes)
{
    const std::unique_ptr<TIFFOpenOptions, Cleanup> options(TIFFOpenOptionsAlloc());
    if (!options) {
        s.reason = std::make_error_code(std::errc::not_enough_memory);
        return {};
    }
    // 0 would mean no limit
    const auto limit = static_cast<tmsize_t>(std::min<std::size_t>(std::max<std::size_t>(maxBytes, 1), SIZE_MAX / 2));
    TIFFOpenOptionsSetMaxSingleMemAlloc(options.get(), limit);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options.get(), limit);
    TIFFOpenOptionsSetErrorHandlerExtR(options.get(), onError, &s);
    TIFFOpenOptionsSetWarningHandlerExtR(options.get(), onWarning, &s);
    return Handle(TIFFClientOpenExt("TIFF", mode, &s, onRead, onWrite, onSeek, onClose, onSize, nullptr, nullptr,
                                    options.get()));
}

template <class T>
constexpr SampleFormat formatOf = std::is_floating_point_v<T> ? SampleFormat::Float
                                  : std::is_signed_v<T>       ? SampleFormat::Int
                                                              : SampleFormat::UInt;

// a * b * c * d, or false when it is over max.
inline bool fits(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t max)
{
    for (const std::uint64_t f : {b, c, d}) {
        if (f && a > max / f)
            return false;
        a *= f;
    }
    return a <= max;
}

} // namespace detail

// Reads one file. Pages count from 0, and every call says which one: there is no current page. Move-only.
// Not for two threads at once; different Readers are independent.
class Reader {
public:
    Reader(Reader&&) noexcept = default;
    Reader& operator=(Reader&& other) noexcept
    {
        tiff_ = std::move(other.tiff_); // first: closing the old file still uses the old stream
        stream_ = std::move(other.stream_);
        maxBytes_ = other.maxBytes_;
        page_ = other.page_;
        return *this;
    }

    // Copies the data, or takes over a std::vector that is moved in.
    static Result<Reader> fromMemory(Input data, std::size_t maxBytes = defaultMaxBytes)
    {
        return fromMemory(Bytes(data.begin(), data.end()), maxBytes);
    }
    static Result<Reader> fromMemory(Bytes&& data, std::size_t maxBytes = defaultMaxBytes)
    {
        auto s = std::make_unique<detail::Stream>();
        s->bytes = std::move(data);
        s->size = s->bytes.size();
        return start(std::move(s), maxBytes);
    }
    static Result<Reader> fromFile(const std::filesystem::path& path, std::size_t maxBytes = defaultMaxBytes)
    {
        auto s = std::make_unique<detail::Stream>();
        errno = 0;
        s->file = detail::openFile(path, false);
        if (!s->file)
            return detail::fail(detail::lastError());
        std::error_code e;
        s->size = std::filesystem::file_size(path, e);
        if (e)
            return detail::fail(e);
        return start(std::move(s), maxBytes);
    }

    // Walks the whole chain. A chain that loops or leads out of the file is an error.
    Result<std::uint32_t> pageCount()
    {
        if (!tiff_)
            return closed();
        stream_->clear();
        stream_->looped = false;
        const std::uint32_t n = TIFFNumberOfDirectories(tiff_.get());
        if (stream_->failed())
            return stream_->error();
        if (stream_->looped)
            return detail::fail(errc::corrupt, "the pages go in a circle after page " + std::to_string(n - 1));
        return n;
    }

    Result<Info> info(std::uint32_t page = 0)
    {
        if (auto ok = select(page); !ok)
            return unexpected<Error>(ok.error());
        TIFF* const t = tiff_.get();
        Info i;
        // The types behind the pointers are those of libtiff's table (tif_dirinfo.c): nothing checks them.
        std::uint16_t bits = 1, samples = 1, format = SAMPLEFORMAT_UINT, photometric = 0, compression = COMPRESSION_NONE,
                      planar = PLANARCONFIG_CONTIG, orientation = ORIENTATION_TOPLEFT, unit = RESUNIT_INCH, extra = 0;
        const std::uint16_t* extras = nullptr;
        TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &i.width);
        TIFFGetField(t, TIFFTAG_IMAGELENGTH, &i.height);
        TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bits);
        TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &samples);
        TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLEFORMAT, &format);
        TIFFGetFieldDefaulted(t, TIFFTAG_COMPRESSION, &compression);
        TIFFGetFieldDefaulted(t, TIFFTAG_PLANARCONFIG, &planar);
        TIFFGetFieldDefaulted(t, TIFFTAG_ORIENTATION, &orientation);
        TIFFGetFieldDefaulted(t, TIFFTAG_RESOLUTIONUNIT, &unit);
        TIFFGetFieldDefaulted(t, TIFFTAG_EXTRASAMPLES, &extra, &extras);
        i.bitsPerSample = bits;
        i.samplesPerPixel = samples;
        i.alpha = extra && extras ? static_cast<Alpha>(extras[0]) : Alpha::None;
        i.sampleFormat = static_cast<SampleFormat>(format);
        i.photometric = TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &photometric) ? photometric : -1;
        i.compression = static_cast<Compression>(compression);
        i.orientation = orientation;
        i.planar = planar == PLANARCONFIG_SEPARATE && samples > 1;
        i.tiled = TIFFIsTiled(t) != 0;
        TIFFGetField(t, TIFFTAG_XRESOLUTION, &i.xResolution);
        TIFFGetField(t, TIFFTAG_YRESOLUTION, &i.yResolution);
        i.resolutionUnit = static_cast<ResolutionUnit>(unit);
        i.text = {text(TIFFTAG_IMAGEDESCRIPTION), text(TIFFTAG_SOFTWARE), text(TIFFTAG_DATETIME)};
        return i;
    }

    // Any layout that libtiff can convert: 1 to 16 bits, gray, palette, RGB, CMYK, YCbCr, CIELab; not float.
    // Warnings, not errors: an alpha channel that is not in the picture (palette, CMYK), an orientation that needs a turn
    // by 90 degrees (5 to 8), because libtiff only mirrors, and CIELab without a white point, which comes out yellowish.
    Result<Image> readRgba(std::uint32_t page = 0)
    {
        const auto i = prepare(page, 4);
        if (!i)
            return unexpected<Error>(i.error());
        TIFF* const t = tiff_.get();
        const bool white = i->photometric == PHOTOMETRIC_MINISWHITE, gray = white || i->photometric == PHOTOMETRIC_MINISBLACK,
                   palette = i->photometric == PHOTOMETRIC_PALETTE, unknown = i->photometric == -1;
        if (i->orientation > ORIENTATION_BOTLEFT)
            detail::keepWarning(*stream_, "the RGBA picture is not turned by 90 degrees, as its orientation asks");
        const float* whitePoint = nullptr; // without it libtiff takes D50, but its matrix is for D65
        if (i->photometric == PHOTOMETRIC_CIELAB && !TIFFGetField(t, TIFFTAG_WHITEPOINT, &whitePoint))
            detail::keepWarning(*stream_, "the page has no white point: the RGBA colors are only approximate");
        if (gray && i->samplesPerPixel == 2 && i->sampleFormat == SampleFormat::UInt) {
            if (i->bitsPerSample == 8)
                return grayToRgba<std::uint8_t>(page, *i);
            if (i->bitsPerSample == 16)
                return grayToRgba<std::uint16_t>(page, *i);
        }
        if (((gray || unknown) && i->samplesPerPixel == 2) || convertsWrongly(*i, white, gray || palette || unknown))
            return detail::fail(errc::unsupported, "libtiff would give a wrong picture for this layout");
        Image image{Bytes(std::size_t{i->width} * i->height * 4), i->width, i->height};
        // libtiff rounds its buffer up to 1024 bytes, and then refuses an uncompressed tile of any other size than the buffer.
        Bytes tile;
        if (i->tiled && i->compression == Compression::None) {
            const auto size = static_cast<std::uint64_t>(TIFFTileSize(t));
            if (size > stream_->size)
                return detail::fail(errc::corrupt, "the file is too small for the size it declares");
            tile.resize(static_cast<std::size_t>(size));
        }
        char why[1024] = "";
        TIFFRGBAImage reader;
        if (!TIFFRGBAImageBegin(&reader, t, 1, why)) // 1: stop at the first error
            return stream_->failed() ? stream_->error() : detail::fail(errc::unsupported, why);
        reader.req_orientation = ORIENTATION_TOPLEFT;
        if (!tile.empty())
            TIFFReadBufferSetup(t, tile.data(), static_cast<tmsize_t>(tile.size()));
        // operator new aligns the bytes for the uint32_t that libtiff writes
        const int ok = TIFFRGBAImageGet(&reader, reinterpret_cast<std::uint32_t*>(image.pixels.data()), i->width, i->height);
        if (!tile.empty())
            TIFFReadBufferSetup(t, nullptr, 1); // back to a buffer of its own
        TIFFRGBAImageEnd(&reader);
        if (!ok || stream_->failed())
            return stream_->error();
        for (std::size_t p = 0; p < image.pixels.size(); p += 4) { // R is in the low byte of the uint32_t
            std::uint32_t v;
            std::memcpy(&v, &image.pixels[p], 4);
            image.pixels[p] = static_cast<std::uint8_t>(TIFFGetR(v));
            image.pixels[p + 1] = static_cast<std::uint8_t>(TIFFGetG(v));
            image.pixels[p + 2] = static_cast<std::uint8_t>(TIFFGetB(v));
            image.pixels[p + 3] = static_cast<std::uint8_t>(TIFFGetA(v));
        }
        if (i->alpha != Alpha::None && (palette || (gray && !i->planar) || i->photometric == PHOTOMETRIC_SEPARATED))
            detail::keepWarning(*stream_, "the alpha channel is not in the RGBA picture");
        return image;
    }

    // The samples as they are. T must be exactly what the page has (see info()): an 8, 16 or 32-bit integer, or float.
    template <class T>
    Result<Raster<T>> read(std::uint32_t page = 0)
    {
        static_assert(std::is_same_v<T, std::uint8_t> || std::is_same_v<T, std::int8_t> || std::is_same_v<T, std::uint16_t> ||
                          std::is_same_v<T, std::int16_t> || std::is_same_v<T, std::uint32_t> ||
                          std::is_same_v<T, std::int32_t> || std::is_same_v<T, float>,
                      "T is an 8, 16 or 32-bit integer of <cstdint>, or float");
        const auto i = prepare(page, 0);
        if (!i)
            return unexpected<Error>(i.error());
        if (i->bitsPerSample != static_cast<int>(sizeof(T) * 8) || i->sampleFormat != detail::formatOf<T>)
            return detail::invalid("the page has samples of another type: see Info::bitsPerSample and sampleFormat");
        if (i->photometric == PHOTOMETRIC_YCBCR)
            return detail::fail(errc::unsupported, "YCbCr samples may be subsampled: use readRgba()");
        Raster<T> r{std::vector<T>(std::size_t{i->width} * i->height * static_cast<std::size_t>(i->samplesPerPixel)),
                    i->width, i->height, i->samplesPerPixel};
        if (!readBlocks(*i, reinterpret_cast<std::uint8_t*>(r.samples.data()), sizeof(T)) || stream_->failed())
            return stream_->error();
        return r;
    }

    // What libtiff found wrong in this file so far but could go on with, the first 100.
    const std::vector<std::string>& warnings() const noexcept
    {
        static const std::vector<std::string> empty;
        return stream_ ? stream_->warnings : empty;
    }

private:
    Reader(std::unique_ptr<detail::Stream> s, detail::Handle t, std::size_t maxBytes)
        : stream_(std::move(s)), tiff_(std::move(t)), maxBytes_(maxBytes)
    {
    }

    static Result<Reader> start(std::unique_ptr<detail::Stream> s, std::size_t maxBytes)
    {
        detail::Handle t = detail::open(*s, "rh", maxBytes); // h: only the header, so a bad first page spoils no other
        if (!t) {
            char start[2] = {};
            s->pos = 0;
            const bool known = detail::onRead(s.get(), start, 2) == 2 && start[0] == start[1] && (start[0] == 'I' || start[0] == 'M');
            return s->error(known ? errc::corrupt : errc::not_tiff);
        }
        return Reader(std::move(s), std::move(t), maxBytes);
    }

    static unexpected<Error> closed() { return detail::invalid("this Reader was moved from"); }

    // libtiff reports an error, but has read the page: a codec that is not built in, a tag that it leaves out.
    static void demote(detail::Stream& s)
    {
        if (!s.message.empty())
            detail::keepWarning(s, s.message);
        s.message.clear();
    }

    Result<void> select(std::uint32_t page)
    {
        if (!tiff_)
            return closed();
        stream_->clear();
        if (page == none) // no file has that many
            return detail::invalid("no such page");
        if (page_ == page) // already there: reading it again would repeat the warnings
            return {};
        page_ = none;
        if (!TIFFSetDirectory(tiff_.get(), page)) {
            if (stream_->failed())
                return stream_->error();
            if (page == 0)
                return detail::fail(errc::corrupt, "the file has no pages");
            return detail::invalid("no such page");
        }
        if (stream_->reason)
            return stream_->error();
        demote(*stream_);
        page_ = page;
        return {};
    }

    // Everything that can be refused before the pixels are allocated. bytesPerPixel 0: as the file has them.
    Result<Info> prepare(std::uint32_t page, std::uint64_t bytesPerPixel)
    {
        auto i = info(page);
        if (!i)
            return i;
        if (!TIFFIsCODECConfigured(static_cast<std::uint16_t>(i->compression)))
            return detail::fail(errc::unsupported, "compression " + std::to_string(static_cast<int>(i->compression)) +
                                                       " is not built in");
        if (i->width == 0 || i->height == 0)
            return detail::fail(errc::corrupt, "the page has no pixels");
        const auto bits = static_cast<std::uint64_t>(i->bitsPerSample), samples = static_cast<std::uint64_t>(i->samplesPerPixel);
        // libtiff counts columns in an int.
        if (i->width > INT32_MAX / 4 || i->height > INT32_MAX ||
            !detail::fits(i->width, i->height, bytesPerPixel ? bytesPerPixel : samples, bytesPerPixel ? 1 : (bits + 7) / 8, maxBytes_))
            return detail::fail(errc::too_large);
        // A small file that declares a huge picture. 0: the codec has no limit.
        const std::uint64_t ratio = TIFFGetMaxCompressionRatio(tiff_.get());
        // Not for YCbCr, which may have fewer samples, nor for fax G3: 250 is measured, and wide 2D pages pack better.
        if (ratio && i->photometric != PHOTOMETRIC_YCBCR && i->compression != Compression::CcittFax3 &&
            stream_->size < UINT64_MAX / 8 / ratio && !detail::fits(i->width, i->height, samples, bits, (stream_->size + 1) * ratio * 8))
            return detail::fail(errc::corrupt, "the file is too small for the size it declares");
        if (i->compression == Compression::None && !blocksAreWhole(*i))
            return detail::fail(errc::corrupt, "a strip or tile has fewer bytes than its pixels need");
        return i;
    }

    // Uncompressed pages only. libtiff does not look at the byte count there: a block that is too short, or missing from
    // the list, would be filled with whatever else is in the file.
    bool blocksAreWhole(const Info& i) const
    {
        TIFF* const t = tiff_.get();
        std::uint32_t rows = 0;
        TIFFGetFieldDefaulted(t, TIFFTAG_ROWSPERSTRIP, &rows);
        const std::uint32_t blocks = i.tiled ? TIFFNumberOfTiles(t) : TIFFNumberOfStrips(t);
        const std::uint32_t inPlane = blocks / (i.planar ? static_cast<std::uint32_t>(i.samplesPerPixel) : 1);
        for (std::uint32_t b = 0; b < blocks; ++b) {
            const std::uint64_t above = std::uint64_t{b % inPlane} * rows;
            const std::uint64_t needs = i.tiled ? TIFFTileSize64(t)
                                                : TIFFVStripSize64(t, static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                                                          rows, above < i.height ? i.height - above : 0)));
            if (TIFFGetStrileByteCount(t, b) < needs)
                return false;
        }
        return true;
    }

    // Layouts that TIFFReadRGBAImage takes, but gives wrong pixels without an error (libtiff 4.7.2, tif_getimage.c).
    bool convertsWrongly(const Info& i, bool white, bool mapped) const
    {
        TIFF* const t = tiff_.get();
        std::uint32_t tileWidth = 0;
        if (i.tiled)
            TIFFGetField(t, TIFFTAG_TILEWIDTH, &tileWidth);
        // putgreytile, put8bitcmaptile: the rows of the last tile column shift, the skipped pixels count as one byte each
        if (mapped && tileWidth && !i.planar && i.samplesPerPixel > 1 && i.bitsPerSample == 8 && i.width % tileWidth != 0)
            return true;
        if (white && i.planar) // putRGBseparate...: not inverted
            return true;
        if (i.photometric == PHOTOMETRIC_YCBCR && !i.tiled && !i.planar) {
            // gtStripContig: a row of 4x4 blocks is no whole number of bytes per line, so the last block loses its colors
            std::uint16_t across = 2, down = 2;
            TIFFGetFieldDefaulted(t, TIFFTAG_YCBCRSUBSAMPLING, &across, &down);
            return down != 0 && TIFFScanlineSize(t) * down != TIFFVStripSize(t, down);
        }
        return false;
    }

    // Gray with a second channel. libtiff drops the alpha of 16-bit pages, does not premultiply 8-bit ones, and has all the
    // faults of convertsWrongly().
    template <class T>
    Result<Image> grayToRgba(std::uint32_t page, const Info& i)
    {
        const auto r = read<T>(page);
        if (!r)
            return unexpected<Error>(r.error());
        Image image{Bytes(r->samples.size() * 2), i.width, i.height};
        const int turn = i.orientation % 4; // 1: as it is, 2: mirrored, 3: turned by 180 degrees, 0: upside down
        const auto to8 = [](T v) { return sizeof(T) == 1 ? unsigned{v} : (unsigned{v} + 128) / 257; };
        std::size_t from = 0;
        for (std::size_t row = 0; row < i.height; ++row)
            for (std::size_t column = 0; column < i.width; ++column, from += 2) {
                const std::size_t x = turn == 2 || turn == 3 ? i.width - 1 - column : column;
                const std::size_t y = turn == 3 || turn == 0 ? i.height - 1 - row : row;
                const unsigned alpha = i.alpha == Alpha::None ? 255 : to8(r->samples[from + 1]);
                unsigned v = to8(r->samples[from]);
                if (i.photometric == PHOTOMETRIC_MINISWHITE)
                    v = 255 - v;
                if (i.alpha == Alpha::Straight)
                    v = (v * alpha + 127) / 255;
                std::uint8_t* const to = &image.pixels[(y * i.width + x) * 4];
                to[0] = to[1] = to[2] = static_cast<std::uint8_t>(v);
                to[3] = static_cast<std::uint8_t>(alpha);
            }
        return image;
    }

    std::string text(std::uint32_t tag) const
    {
        char* s = nullptr;
        return TIFFGetField(tiff_.get(), tag, &s) && s ? std::string(s) : std::string();
    }

    // Strips and tiles, chunky and planar, into interleaved rows without padding.
    bool readBlocks(const Info& i, std::uint8_t* out, std::size_t sampleSize)
    {
        TIFF* const t = tiff_.get();
        const auto samples = static_cast<std::size_t>(i.samplesPerPixel);
        const std::size_t inBlock = i.planar ? 1 : samples; // samples of one pixel in one block
        const std::size_t pixel = samples * sampleSize, blockPixel = inBlock * sampleSize;
        std::uint32_t blockWidth = i.width, blockHeight = i.height;
        if (i.tiled) {
            if (!TIFFGetField(t, TIFFTAG_TILEWIDTH, &blockWidth) || !TIFFGetField(t, TIFFTAG_TILELENGTH, &blockHeight))
                return false;
        } else {
            TIFFGetFieldDefaulted(t, TIFFTAG_ROWSPERSTRIP, &blockHeight);
            blockHeight = std::min<std::uint32_t>(blockHeight, i.height);
        }
        if (blockWidth == 0 || blockHeight == 0)
            return false;
        const std::size_t blockRow = std::size_t{blockWidth} * blockPixel;
        if (!detail::fits(blockWidth, blockHeight, inBlock, sampleSize, maxBytes_)) {
            stream_->reason = errc::too_large;
            return false;
        }
        const tmsize_t whole = i.tiled ? TIFFTileSize(t) : TIFFStripSize(t);
        if (whole <= 0 || static_cast<std::uint64_t>(whole) != std::uint64_t{blockRow} * blockHeight)
            return false; // libtiff counts otherwise than we do: do not guess
        Bytes block(static_cast<std::size_t>(whole));
        for (std::size_t plane = 0; plane < (i.planar ? samples : 1); ++plane)
            for (std::uint64_t y = 0; y < i.height; y += blockHeight)
                for (std::uint64_t x = 0; x < i.width; x += blockWidth) {
                    const auto rows = static_cast<std::size_t>(std::min<std::uint64_t>(blockHeight, i.height - y));
                    const auto columns = static_cast<std::size_t>(std::min<std::uint64_t>(blockWidth, i.width - x));
                    const auto col = static_cast<std::uint32_t>(x), row = static_cast<std::uint32_t>(y);
                    const auto sample = static_cast<std::uint16_t>(plane);
                    const auto want = static_cast<tmsize_t>(i.tiled ? block.size() : blockRow * rows);
                    const tmsize_t got = i.tiled ? TIFFReadEncodedTile(t, TIFFComputeTile(t, col, row, 0, sample), block.data(), want)
                                                 : TIFFReadEncodedStrip(t, TIFFComputeStrip(t, row, sample), block.data(), want);
                    if (got != want)
                        return false;
                    for (std::size_t r = 0; r < rows; ++r) {
                        const std::uint8_t* from = &block[r * blockRow];
                        std::uint8_t* to = out + ((static_cast<std::size_t>(y) + r) * i.width + static_cast<std::size_t>(x)) * pixel +
                                           plane * sampleSize;
                        if (blockPixel == pixel)
                            std::memcpy(to, from, columns * pixel);
                        else
                            for (std::size_t c = 0; c < columns; ++c, from += blockPixel, to += pixel)
                                std::memcpy(to, from, blockPixel);
                    }
                }
        return true;
    }

    std::unique_ptr<detail::Stream> stream_; // before tiff_: closing it still uses the stream
    detail::Handle tiff_;
    std::size_t maxBytes_;
    static constexpr std::uint32_t none = UINT32_MAX;
    std::uint32_t page_ = none; // the one that libtiff has loaded
};

// Writes one file, page after page. Only finish() says that all of it is written. Move-only.
class Writer {
public:
    Writer(Writer&&) noexcept = default;
    Writer& operator=(Writer&& other) noexcept
    {
        tiff_ = std::move(other.tiff_); // first: closing the old file still writes to the old stream
        stream_ = std::move(other.stream_);
        pages_ = other.pages_;
        return *this;
    }

    static Result<Writer> toMemory(Kind kind = Kind::Classic) { return start(std::make_unique<detail::Stream>(), kind); }

    // Replaces the file.
    static Result<Writer> toFile(const std::filesystem::path& path, Kind kind = Kind::Classic)
    {
        auto s = std::make_unique<detail::Stream>();
        errno = 0;
        s->file = detail::openFile(path, true);
        if (!s->file)
            return detail::fail(detail::lastError());
        return start(std::move(s), kind);
    }

    Result<void> add(const ImageView& page, const WriteOptions& options = {}) { return addPage(page, options); }
    Result<void> add(const ImageView16& page, const WriteOptions& options = {}) { return addPage(page, options); }
    Result<void> add(const ImageViewF& page, const WriteOptions& options = {}) { return addPage(page, options); }

    // Closes the file, and gives its bytes for toMemory() (none for toFile()). Nothing can be added after it.
    // After a page that failed in libtiff or on the disk this gives that error again.
    Result<Bytes> finish()
    {
        if (!tiff_)
            return detail::invalid("this Writer is already finished or moved from");
        const bool empty = pages_ == 0;
        tiff_.reset(); // may still write
        const auto s = std::move(stream_);
        if (s->file) {
            errno = 0;
            if (std::fclose(s->file.release()) != 0 && !s->reason)
                s->reason = detail::lastError();
        }
        if (s->failed())
            return s->error(std::make_error_code(std::errc::io_error));
        if (empty)
            return detail::invalid("a TIFF file needs at least one page");
        return std::move(s->bytes);
    }

private:
    Writer(std::unique_ptr<detail::Stream> s, detail::Handle t) : stream_(std::move(s)), tiff_(std::move(t)) {}

    static Result<Writer> start(std::unique_ptr<detail::Stream> s, Kind kind)
    {
        detail::Handle t = detail::open(*s, kind == Kind::BigTiff ? "w8" : "w", SIZE_MAX);
        if (!t)
            return s->error(std::make_error_code(std::errc::io_error));
        return Writer(std::move(s), std::move(t));
    }

    template <class T>
    Result<void> addPage(const BasicImageView<T>& page, const WriteOptions& o)
    {
        if (!tiff_)
            return detail::invalid("this Writer is already finished or moved from");
        if (stream_->failed()) // the file is already broken
            return stream_->error(std::make_error_code(std::errc::io_error));
        if (page.format < PixelFormat::Gray || page.format > PixelFormat::RGBA)
            return detail::invalid("unknown pixel format");
        const std::size_t samples = channels(page.format);
        if (page.width == 0 || page.height == 0 || page.width > INT32_MAX / 4 || page.height > INT32_MAX)
            return detail::invalid("the size of the picture is out of range");
        const std::size_t row = page.width * samples;
        if (page.stride < row || page.pixels.size() < row || (page.pixels.size() - row) / page.stride < page.height - 1)
            return detail::invalid("the pixels are fewer than the size and the stride need");
        const bool packs = o.compression == Compression::Lzw || o.compression == Compression::Deflate;
        if (!packs && o.compression != Compression::None && o.compression != Compression::PackBits)
            return detail::invalid("this compression is not for writing");
        if (o.predictor != Predictor::None &&
            (!packs || o.predictor != (std::is_same_v<T, float> ? Predictor::FloatingPoint : Predictor::Horizontal)))
            return detail::invalid("this predictor does not go with the compression or the samples");
        for (const float r : {o.xResolution, o.yResolution}) // written as a ratio of two 32-bit numbers
            if (!(r == 0 || (r >= 1e-9f && r <= 4e9f)))
                return detail::invalid("the resolution is out of range");
        if (o.resolutionUnit < ResolutionUnit::None || o.resolutionUnit > ResolutionUnit::Centimeter)
            return detail::invalid("unknown resolution unit");
        for (const std::string* s : {&o.text.description, &o.text.software, &o.text.dateTime})
            if (s->find('\0') != std::string::npos)
                return detail::invalid("a NUL in a text"); // C would stop there
        if (!o.text.dateTime.empty() && o.text.dateTime.size() != 19)
            return detail::invalid("dateTime is not YYYY:MM:DD HH:MM:SS");
        if (!writePage(page, o, samples, row) || stream_->failed()) {
            if (!stream_->failed())
                stream_->reason = std::make_error_code(std::errc::io_error); // keep it for finish()
            return stream_->error(std::make_error_code(std::errc::io_error));
        }
        ++pages_;
        return {};
    }

    template <class T>
    bool writePage(const BasicImageView<T>& page, const WriteOptions& o, std::size_t samples, std::size_t row)
    {
        TIFF* const t = tiff_.get();
        // Variadic: the casts give exactly the types that libtiff reads (tif_dirinfo.c), after promotion.
        const auto number = [t](std::uint32_t tag, int v) { return TIFFSetField(t, tag, v) != 0; };
        const auto text = [t](std::uint32_t tag, const std::string& v) { return v.empty() || TIFFSetField(t, tag, v.c_str()) != 0; };
        bool ok = TIFFSetField(t, TIFFTAG_IMAGEWIDTH, page.width) && TIFFSetField(t, TIFFTAG_IMAGELENGTH, page.height) &&
                  number(TIFFTAG_BITSPERSAMPLE, sizeof(T) * 8) && number(TIFFTAG_SAMPLESPERPIXEL, static_cast<int>(samples)) &&
                  number(TIFFTAG_SAMPLEFORMAT, static_cast<int>(detail::formatOf<T>)) &&
                  number(TIFFTAG_PHOTOMETRIC, samples > 2 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK) &&
                  number(TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) && number(TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) &&
                  number(TIFFTAG_COMPRESSION, static_cast<int>(o.compression));
        if (ok && samples % 2 == 0) {
            const std::uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
            ok = TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &alpha) != 0;
        }
        if (ok && o.predictor != Predictor::None)
            ok = number(TIFFTAG_PREDICTOR, static_cast<int>(o.predictor));
        if (ok && (o.xResolution > 0 || o.yResolution > 0)) // libtiff writes both or none
            ok = TIFFSetField(t, TIFFTAG_XRESOLUTION, static_cast<double>(o.xResolution > 0 ? o.xResolution : o.yResolution)) &&
                 TIFFSetField(t, TIFFTAG_YRESOLUTION, static_cast<double>(o.yResolution > 0 ? o.yResolution : o.xResolution)) &&
                 number(TIFFTAG_RESOLUTIONUNIT, static_cast<int>(o.resolutionUnit));
        ok = ok && text(TIFFTAG_IMAGEDESCRIPTION, o.text.description) && text(TIFFTAG_SOFTWARE, o.text.software) &&
             text(TIFFTAG_DATETIME, o.text.dateTime);
        if (!ok)
            return false;
        const std::uint32_t rows = std::min<std::uint32_t>(TIFFDefaultStripSize(t, 0), page.height);
        if (rows == 0 || !TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, rows))
            return false;
        std::vector<T> strip(row * rows); // a copy: libtiff may change what it is given
        std::uint32_t index = 0;
        for (std::uint32_t y = 0; y < page.height; ++index) {
            const std::uint32_t n = std::min<std::uint32_t>(rows, page.height - y);
            for (std::uint32_t r = 0; r < n; ++r)
                std::memcpy(&strip[r * row], page.pixels.data() + (std::size_t{y} + r) * page.stride, row * sizeof(T));
            const auto size = static_cast<tmsize_t>(n * row * sizeof(T));
            if (TIFFWriteEncodedStrip(t, index, strip.data(), size) != size)
                return false;
            y += n;
        }
        return TIFFWriteDirectory(t) != 0;
    }

    std::unique_ptr<detail::Stream> stream_; // before tiff_: closing it still writes
    detail::Handle tiff_;
    std::size_t pages_ = 0;
};

}} // namespace tif::cxx23 or tif::cxx17
