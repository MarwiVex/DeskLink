#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>

#include "transfer/wic_png.h"

#include <cstring>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CHECK(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);

    // Construct a 4x4 32-bit BGRA bottom-up BITMAPV5HEADER DIB with distinct alpha values
    constexpr int W = 4;
    constexpr int H = 4;
    std::vector<uint8_t> dib(sizeof(BITMAPV5HEADER) + W * H * 4, 0);
    auto* hdr = reinterpret_cast<BITMAPV5HEADER*>(dib.data());
    hdr->bV5Size = sizeof(BITMAPV5HEADER);
    hdr->bV5Width = W;
    hdr->bV5Height = H;
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_RGB;
    hdr->bV5SizeImage = W * H * 4;

    uint8_t* px = dib.data() + sizeof(BITMAPV5HEADER);
    for (int i = 0; i < W * H; ++i) {
        px[i * 4 + 0] = static_cast<uint8_t>(10 + i * 10); // B
        px[i * 4 + 1] = static_cast<uint8_t>(20 + i * 8);  // G
        px[i * 4 + 2] = static_cast<uint8_t>(30 + i * 5);  // R
        px[i * 4 + 3] = (i % 3 == 0) ? 0x00 : ((i % 3 == 1) ? 0x80 : 0xFF); // Alpha
    }

    // 1. Encode DIBV5 -> lossless PNG
    std::vector<uint8_t> png;
    CHECK(wic_dib_to_png(dib.data(), dib.size(), png));
    CHECK(png.size() > 16);
    CHECK(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');

    // 2. Decode PNG -> BITMAPV5HEADER DIBV5 & verify dimensions + 32-bit alpha preserved
    std::vector<uint8_t> out_dib;
    CHECK(wic_png_to_dibv5(png.data(), png.size(), out_dib));
    CHECK(out_dib.size() == sizeof(BITMAPV5HEADER) + W * H * 4);

    const auto* out_hdr = reinterpret_cast<const BITMAPV5HEADER*>(out_dib.data());
    CHECK(out_hdr->bV5Width == W);
    CHECK(out_hdr->bV5Height == H);
    CHECK(out_hdr->bV5BitCount == 32);

    const uint8_t* out_px = out_dib.data() + sizeof(BITMAPV5HEADER);
    for (int i = 0; i < W * H; ++i) {
        CHECK(out_px[i * 4 + 3] == px[i * 4 + 3]);
    }

    if (SUCCEEDED(hr)) CoUninitialize();
    std::cout << "test_clipboard_png PASSED\n";
    return 0;
}
