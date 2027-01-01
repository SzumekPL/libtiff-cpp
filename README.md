<p align="center">
  <img width="592" src="docs/logo.svg" alt="libtiff-cpp: tiff images for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-14b8a6?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/libtiff-4.7.2-e879f9?style=flat-square" alt="libtiff 4.7.2">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 23 lines in C, 4 with libtiff-cpp">

**The libtiff you know, without the pain of C.**

A small C++17/C++23 wrapper for [libtiff](https://gitlab.com/libtiff/libtiff) 4.7.2, the C library that reads and writes TIFF images.

- **Easy:** pages by number, pixels in a `std::vector`, no `TIFFGetField` with a changing list of arguments.
- **Safe:** files close themselves, and a memory limit protects you from false sizes.
- **Clear:** errors are values (`std::expected`), never half of an image, or exceptions with `tif::orThrow`.
- **Small:** one header, C++17 or C++23.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(libtiff-cpp)
target_link_libraries(my_app PRIVATE libtiff_cpp::libtiff_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(libtiff_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE libtiff_cpp::libtiff_cpp)
```

The install puts the headers `tiff.h`, `tiffio.h`, `tiffconf.h`, `tiffvers.h` and the two C++17 headers in the subfolder `libtiff_cpp`, and names the C library (libtiff together with zlib) `libtiff_cpp_c`, so it does not overwrite the files of a system libtiff or zlib.

</details>

### Step 2. Use it

```cpp
#include <tiff.hpp>
#include <cstdint>
#include <cstdio>
#include <vector>

int main()
{
    // 100 x 50 RGB pixels, one row after another
    const std::vector<std::uint8_t> pixels(100 * 50 * 3, 200);

    auto writer = tif::Writer::toFile("gray.tif");
    if (!writer) {
        std::fprintf(stderr, "toFile: %s\n", writer.error().message.c_str());
        return 1;
    }
    (void)writer->add(tif::ImageView{pixels, 100, 50, 100 * 3, tif::PixelFormat::RGB}); // finish() repeats the error
    if (auto done = writer->finish(); !done) { // only this says that everything is on the disk
        std::fprintf(stderr, "finish: %s\n", done.error().message.c_str());
        return 1;
    }

    auto reader = tif::Reader::fromFile("gray.tif");
    if (!reader) {
        std::fprintf(stderr, "fromFile: %s\n", reader.error().message.c_str());
        return 1;
    }
    auto image = reader->readRgba(); // the first page, always 8-bit RGBA
    if (!image) {
        std::fprintf(stderr, "readRgba: %s\n", image.error().message.c_str());
        return 1;
    }
    std::printf("%u x %u, %zu bytes\n", image->width, image->height, image->pixels.size());
}
```

In memory, several pages and raw samples, here with exceptions (`tif::orThrow` throws `std::system_error`):

```cpp
tif::WriteOptions options;
options.compression = tif::Compression::Deflate;
options.predictor = tif::Predictor::FloatingPoint; // for float; for 8 and 16 bits Horizontal
options.text.description = "height map";

tif::Writer writer = tif::orThrow(tif::Writer::toMemory());
tif::orThrow(writer.add(tif::ImageViewF{heights, width, height, width, tif::PixelFormat::Gray}, options));
tif::orThrow(writer.add(tif::ImageView{preview, 2, 2, 2, tif::PixelFormat::Gray})); // the second page
std::vector<std::uint8_t> file = tif::orThrow(writer.finish());

tif::Reader reader = tif::orThrow(tif::Reader::fromMemory(std::move(file)));
const std::uint32_t pages = tif::orThrow(reader.pageCount()); // once: it goes through the whole file
for (std::uint32_t page = 0; page < pages; ++page) {
    const tif::Info info = tif::orThrow(reader.info(page));
    if (info.sampleFormat == tif::SampleFormat::Float && info.bitsPerSample == 32) {
        const tif::Raster<float> map = tif::orThrow(reader.read<float>(page)); // exactly what is in the file
        std::cout << info.text.description << ": " << map.samples[0] << '\n';
    }
}
for (const std::string& warning : reader.warnings())
    std::cerr << warning << '\n';
```

## 📖 API

| Call | What it does |
|---|---|
| `tif::Reader::fromMemory(data, maxBytes)` | Opens a file from memory. It copies the data; it takes over a `std::vector<std::uint8_t>` given with `std::move` without a copy. |
| `tif::Reader::fromFile(path, maxBytes)` | Opens a file from the disk. The path is a `std::filesystem::path`, so letters outside ASCII work on Windows too. |
| `Reader::pageCount()` | The number of pages. A chain of pages that goes in a loop or outside the file is an error. |
| `Reader::info(page = 0)` | `tif::Info`: `width`, `height`, `bitsPerSample`, `samplesPerPixel`, `alpha`, `sampleFormat`, `photometric`, `compression`, `orientation`, `planar`, `tiled`, `xResolution`, `yResolution`, `resolutionUnit` and `text` (`description`, `software`, `dateTime`). |
| `Reader::readRgba(page = 0)` | A page as a `tif::Image`: 8-bit RGBA, the top row first. |
| `Reader::read<T>(page = 0)` | Raw samples as a `tif::Raster<T>`. `T` is `std::uint8_t`, `int8_t`, `uint16_t`, `int16_t`, `uint32_t`, `int32_t` or `float`, exactly as in the file. |
| `Reader::warnings()` | What libtiff found wrong in the file, but went on. The first 100. |
| `tif::Writer::toMemory(kind = Classic)`, `tif::Writer::toFile(path, kind = Classic)` | Starts a new file. `tif::Kind::BigTiff` is for files over 4 GB. |
| `Writer::add(view, options = {})` | Adds a page: 8 bits (`tif::ImageView`), 16 bits (`tif::ImageView16`) or `float` (`tif::ImageViewF`). |
| `Writer::finish()` | Closes the file and returns its bytes (empty for `toFile`). Only its OK means that everything is written. |
| `tif::WriteOptions` | `compression` (`None`, `Lzw`, `Deflate`, `PackBits`; `Lzw` by default), `predictor`, `xResolution`, `yResolution`, `resolutionUnit`, `text`. |
| `tif::PixelFormat` | `Gray`, `GrayAlpha`, `RGB`, `RGBA`: the order of samples in a view. |
| `tif::Input` | The input of `fromMemory`: `std::string`, `std::vector<std::uint8_t>`, `std::span`, a literal, without a cast. |
| `tif::Bytes` | `std::vector<std::uint8_t>` |
| `tif::Result<T>` | `tif::expected<T, tif::Error>` |
| `tif::expected`, `tif::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `tif::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

The namespace is `tif` and not `tiff`, because `tiffio.h` has a global `struct tiff`.

## 🖼️ What you get when reading

- **`readRgba`** accepts almost every layout: 1–16 bits, gray, palette, RGB, CMYK, YCbCr and CIELab, strips and tiles, samples together and apart. It does not accept `float`.
- **In `readRgba` the color is multiplied by alpha**, as libtiff does it (in `png::Image` from libpng-cpp it is not). libtiff takes an extra RGB channel, when the file does not say what it is, for alpha.
- **Orientation.** `readRgba` flips the image as the file says, but does not rotate it by 90° (`orientation` 5–8), because libtiff does not do this. There is a warning then.
- **CIELab without the WhitePoint tag** has only approximate colors in `readRgba`: libtiff mixes two white points, and gray comes out yellowish. There is a warning then.
- **`read<T>`** converts nothing: samples are in turns (`samples[(y * width + x) * channels + c]`), in the byte order of your machine, without rotating. `info().photometric`, `alpha` and `orientation` say what they are. A wrong type `T` is the error `invalid_argument`. Read YCbCr with `readRgba`.
- **A damaged file** gives an error, never half of an image. The exception is fax (CCITT), which has no checksums: libtiff sometimes only reports wrong rows in `warnings()`.
- **Pages** are independent: a wrong page does not break others. Opening a file reads only the header, so only `info` or reading reports a damaged page, also the first one. Each call says which page it is about.
- **`maxBytes`** (by default `tif::defaultMaxBytes`, 1 GiB) limits separately the pixels of one page and the memory that libtiff itself takes. A limit below 100 kB is too small for its own LZW tables.

## 💾 Writing

- Each page has its own options, format and depth. libtiff chooses the strips (about 8 kB).
- When you give only one resolution, it is for both directions.
- A predictor (`Horizontal` for 8 and 16 bits, `FloatingPoint` for `float`) usually makes the file smaller, and works only with `Lzw` and `Deflate`.
- Alpha is written as not multiplied (`tif::Alpha::Straight`).
- `dateTime` has the form `YYYY:MM:DD HH:MM:SS`. The wrapper checks only the length. Texts are written byte for byte, and TIFF expects ASCII in them, so another program can show letters outside ASCII wrong.
- `toFile` replaces an existing file at once. After an error an incomplete file can stay.
- A `Writer` without `finish()` also closes the file, but does not tell you about an error.

## 🚨 Errors

`result.error()` is `tif::Error { std::error_code code; std::string message; }`. libtiff has no error codes, only texts, so the codes come from the wrapper (category `"libtiff"`). Compare like this: `e.code == tif::errc::corrupt`.

| Code | When |
|---|---|
| `tif::errc::not_tiff` | the data does not start like a TIFF, also when it is empty |
| `tif::errc::corrupt` | everything else that libtiff rejects, and an image decoded only in part; `message` is its own text |
| `tif::errc::unsupported` | a correct file, but this codec or layout is not here |
| `tif::errc::too_large` | over `maxBytes` |
| `std::errc::invalid_argument` | there is no such page, a wrong type `T`, a wrong view or options, an object after a move or after `finish()`, a path with a NUL character; `message` says what is wrong |
| `std::errc::not_enough_memory` | libtiff did not get memory |
| `std::errc::no_such_file_or_directory` and others from `errno` | an error when opening, reading or writing a file |

Codecs: no compression, LZW, PackBits, CCITT (fax, only reading) and Deflate. There is no JPEG, LZMA, Zstd, WebP, JBIG, LERC, LogLuv and PixarLog, also when their libraries are in the system: `info()` works, and reading pixels returns `unsupported`.

## 🔍 Differences from the C API

The test compares the wrapper with raw libtiff: the bytes of written files, pixels and texts of errors. It uses the test images of libtiff, all formats and codecs, files cut in every place, damaged bytes, wrong values in every important tag, both byte orders, pages in a loop and a failed write. The differences below are there on purpose. They are fixes:

<details>
<summary><b>Show all 8 differences</b></summary>
<br>

1. **An error while reading is an error.** In C some calls then return OK.
2. **`maxBytes` and sizes that are not true.** A small file that says it is a huge image is rejected before memory is allocated.
3. **Pages in a loop are an error.** C gives a warning and the number of pages before the loop.
4. **You can see an error of closing.** `TIFFClose` returns nothing, so a full disk looks like success.
5. **`readRgba` does not silently give a wrong image.** In gray with alpha, libtiff 4.7.2 loses 16-bit alpha and does not multiply by 8-bit alpha; the wrapper calculates this format itself. Three rare layouts that C converts wrong are `unsupported`: 8-bit tiles, gray or with a palette and an extra channel, when the width of the image is not a multiple of the tile; separate planes with white as zero; YCbCr 4×4 with an odd number of blocks in a row of a strip. When alpha does not go into the image (palette, CMYK), there is a warning.
6. **A too short strip without compression is an error.** C fills it with what is further in the file. The exception: when a page has only one strip, libtiff corrects its length itself, and only a warning in `warnings()` is left.
7. **Small tiles without compression always work.** C reads them to RGBA only from a file mapped in memory.
8. **Nothing is printed.** Without your own handler functions, C writes warnings and errors to stderr. The wrapper does not touch the global handler functions.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler with C++17 or newer. With FetchContent, CMake downloads libtiff (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and zlib 1.4, and builds one static library from them, without the libtiff programs and tests. You do not need a system zlib or libtiff. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer libtiff release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow). It watches and updates the zlib tag in the same way.

</details>

## 🚧 Limits

- Not supported: writing tiles, a palette and 1 bit, SubIFD, EXIF and GPS, your own tags, color profiles, changing an existing file, and old JPEG in TIFF (OJPEG).
- `read<T>` does not read samples below 8 bits, 64-bit, `half` and complex ones.
- A whole page goes to memory at once; you cannot read it in parts.
- You can move `Reader` and `Writer`, but you cannot copy them. One object is not for two threads at the same time, separate ones are independent.
- The result is a normal `std::vector`: when there is no memory for it, `fromMemory`, `readRgba`, `read` and `add` throw `std::bad_alloc`.

## 📄 License

libtiff has its own MIT/BSD-style license (the LibTIFF license, file `LICENSE.md` in its source), and zlib the zlib license. Both allow any use, also in closed programs, and both libraries are linked statically here. The libtiff license requires that its copyright notices are in the documentation of your program. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
