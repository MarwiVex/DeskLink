#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>

#include "transfer/wic_png.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace desklink {

namespace {
class ScopedCoInit {
public:
    ScopedCoInit() {
        hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr_ == RPC_E_CHANGED_MODE) {
            hr_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        }
    }
    ~ScopedCoInit() {
        if (hr_ == S_OK || hr_ == S_FALSE) CoUninitialize();
    }
private:
    HRESULT hr_ = E_FAIL;
};

bool stream_to_vector(IStream* stream, std::vector<uint8_t>& out) {
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
    const size_t sz = static_cast<size_t>(stat.cbSize.QuadPart);
    if (sz == 0) return false;
    out.resize(sz);
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG read_bytes = 0;
    return SUCCEEDED(stream->Read(out.data(), static_cast<ULONG>(sz), &read_bytes)) && read_bytes == sz;
}
} // namespace

bool wic_dib_to_png(const uint8_t* dib_data, size_t dib_len, std::vector<uint8_t>& out_png) {
    if (!dib_data || dib_len < sizeof(BITMAPINFOHEADER)) return false;

    BITMAPINFOHEADER bih{};
    std::memcpy(&bih, dib_data, sizeof(BITMAPINFOHEADER));
    if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dib_len) return false;

    const int32_t w = bih.biWidth;
    const int32_t h_raw = bih.biHeight;
    const int32_t h = std::abs(h_raw);
    const bool bottom_up = (h_raw > 0);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
    if (bih.biBitCount != 24 && bih.biBitCount != 32) return false;

    size_t mask_bytes = 0;
    if (bih.biSize == sizeof(BITMAPINFOHEADER) && bih.biCompression == BI_BITFIELDS) {
        mask_bytes = 12;
    }
    const size_t pixel_offset = static_cast<size_t>(bih.biSize) + mask_bytes;
    const size_t src_stride = ((static_cast<size_t>(w) * bih.biBitCount + 31) / 32) * 4;
    if (pixel_offset + src_stride * static_cast<size_t>(h) > dib_len) return false;

    std::vector<uint8_t> bgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    const uint8_t* src_pixels = dib_data + pixel_offset;

    for (int32_t y = 0; y < h; ++y) {
        const int32_t src_y = bottom_up ? (h - 1 - y) : y;
        const uint8_t* srow = src_pixels + static_cast<size_t>(src_y) * src_stride;
        uint8_t* drow = bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        if (bih.biBitCount == 32) {
            std::memcpy(drow, srow, static_cast<size_t>(w) * 4);
        } else {
            for (int32_t x = 0; x < w; ++x) {
                drow[x * 4 + 0] = srow[x * 3 + 0];
                drow[x * 4 + 1] = srow[x * 3 + 1];
                drow[x * 4 + 2] = srow[x * 3 + 2];
                drow[x * 4 + 3] = 255;
            }
        }
    }

    ScopedCoInit co;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }

    bool ok = false;
    IStream* mem_stream = SHCreateMemStream(nullptr, 0);
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;

    if (mem_stream &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(mem_stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h))) &&
            SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 4),
                                         static_cast<UINT>(bgra.size()), bgra.data())) &&
            SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(encoder->Commit())) {
            ok = stream_to_vector(mem_stream, out_png);
        }
    }

    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (mem_stream) mem_stream->Release();
    factory->Release();
    return ok;
}

bool wic_png_to_dibv5(const uint8_t* png_data, size_t png_len, std::vector<uint8_t>& out_dibv5) {
    if (!png_data || png_len == 0) return false;

    ScopedCoInit co;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }

    bool ok = false;
    IStream* mem_stream = SHCreateMemStream(png_data, static_cast<UINT>(png_len));
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;

    if (mem_stream &&
        SUCCEEDED(factory->CreateDecoderFromStream(mem_stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) &&
        SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 16384 && h <= 16384) {
            const UINT stride = w * 4;
            const size_t px_bytes = static_cast<size_t>(stride) * h;
            std::vector<uint8_t> top_down(px_bytes);
            if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(px_bytes), top_down.data()))) {
                out_dibv5.resize(sizeof(BITMAPV5HEADER) + px_bytes);
                BITMAPV5HEADER hdr{};
                hdr.bV5Size = sizeof(BITMAPV5HEADER);
                hdr.bV5Width = static_cast<LONG>(w);
                hdr.bV5Height = static_cast<LONG>(h); // Positive = bottom-up DIB
                hdr.bV5Planes = 1;
                hdr.bV5BitCount = 32;
                hdr.bV5Compression = BI_BITFIELDS;
                hdr.bV5SizeImage = static_cast<DWORD>(px_bytes);
                hdr.bV5RedMask = 0x00FF0000;
                hdr.bV5GreenMask = 0x0000FF00;
                hdr.bV5BlueMask = 0x000000FF;
                hdr.bV5AlphaMask = 0xFF000000;
                hdr.bV5CSType = LCS_sRGB;
                hdr.bV5Intent = LCS_GM_IMAGES;
                std::memcpy(out_dibv5.data(), &hdr, sizeof(BITMAPV5HEADER));

                uint8_t* dst = out_dibv5.data() + sizeof(BITMAPV5HEADER);
                for (UINT y = 0; y < h; ++y) {
                    const uint8_t* srow = top_down.data() + static_cast<size_t>(h - 1 - y) * stride;
                    std::memcpy(dst + static_cast<size_t>(y) * stride, srow, stride);
                }
                ok = true;
            }
        }
    }

    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (mem_stream) mem_stream->Release();
    factory->Release();
    return ok;
}

} // namespace desklink
