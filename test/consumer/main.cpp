#ifdef _WIN32
#include <windows.h> // without NOMINMAX on purpose: its min/max macros must not break tiff.hpp
#endif
#include <tiff.hpp>

int main()
{
    const tif::Bytes gray{1, 2, 3, 4, 5, 6};
    auto writer = tif::Writer::toMemory();
    if (!writer || !writer->add(tif::ImageView{gray, 3, 2, 3, tif::PixelFormat::Gray}))
        return 1;
    auto file = writer->finish();
    if (!file)
        return 1;
    auto reader = tif::Reader::fromMemory(std::move(*file));
    if (!reader)
        return 1;
    const auto back = reader->read<std::uint8_t>();
    return back && back->samples == gray ? 0 : 1;
}
