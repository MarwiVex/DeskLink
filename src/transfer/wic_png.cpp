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
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace desklink {

namespace {
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T* get() const { return ptr_; }
    T** put() {
        reset();
        return &ptr_;
    }
    void attach(T* p) {
        reset();
        ptr_ = p;
    }
    void reset() {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

class ScopedCoInit {
public:
    ScopedCoInit() {
        hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr_ == RPC_E_CHANGED_MODE) {
            hr_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        }
    }
    ~ScopedCoInit() {
        if (hr_ == S_OK || hr_ == S_FALSE) {
            CoUninitialize();
        }
    }
    ScopedCoInit(const ScopedCoInit&) = delete;
    ScopedCoInit& operator=(const ScopedCoInit&) = delete;

    bool ok() const { return SUCCEEDED(hr_); }

private:
    HRESULT hr_ = E_FAIL;
};

bool stream_to_vector(IStream* stream, std::vector<uint8_t>& out) {
    if (!stream) return false;
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
    const uint64_t qsz = stat.cbSize.QuadPart;
    if (qsz == 0 || qsz > 256ULL * 1024ULL * 1024ULL) return false;
    const size_t sz = static_cast<size_t>(qsz);
    out.resize(sz);

    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;

    size_t total_read = 0;
    while (total_read < sz) {
        const ULONG chunk = static_cast<ULONG>(std::min<size_t>(sz - total_read, 1024ULL * 1024ULL));
        ULONG got = 0;
        if (FAILED(stream->Read(out.data() + total_read, chunk, &got)) || got == 0) {
            return false;
        }
        total_read += got;
    }
    return total_read == sz;
}

uint32_t extract_masked_channel(uint32_t pixel, uint32_t mask) {
    if (mask == 0) return 0;
    const unsigned shift = static_cast<unsigned>(std::countr_zero(mask));
    const uint32_t shifted = (pixel & mask) >> shift;
    const uint32_t max_val = mask >> shift;
    if (max_val == 255) return shifted;
    if (max_val == 0) return 0;
    return (shifted * 255U + (max_val / 2U)) / max_val;
}
} // namespace

bool wic_dib_to_png(const uint8_t* dib_data, size_t dib_len, std::vector<uint8_t>& out_png) {
    if (!dib_data || dib_len < sizeof(BITMAPINFOHEADER)) return false;

    BITMAPINFOHEADER bih{};
    std::memcpy(&bih, dib_data, sizeof(BITMAPINFOHEADER));
    if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dib_len) return false;
    if (bih.biPlanes != 1) return false;

    const int32_t w = bih.biWidth;
    const int32_t h_raw = bih.biHeight;
    if (w <= 0 || h_raw == 0 || h_raw == std::numeric_limits<int32_t>::min()) return false;
    const int32_t h = (h_raw < 0) ? -h_raw : h_raw;
    const bool bottom_up = (h_raw > 0);
    if (w > 16384 || h > 16384) return false;

    if (bih.biBitCount != 24 && bih.biBitCount != 32) return false;
    if (bih.biCompression != BI_RGB && bih.biCompression != BI_BITFIELDS) return false;
    if (bih.biBitCount == 24 && bih.biCompression != BI_RGB) return false;

    size_t mask_bytes = 0;
    if (bih.biSize == sizeof(BITMAPINFOHEADER) && bih.biCompression == BI_BITFIELDS) {
        mask_bytes = 3 * sizeof(DWORD);
    }

    const size_t header_bytes = static_cast<size_t>(bih.biSize);
    if (mask_bytes > dib_len - header_bytes) return false;

    if (bih.biClrUsed > (dib_len - header_bytes - mask_bytes) / sizeof(RGBQUAD)) {
        return false;
    }
    const size_t color_table_bytes = static_cast<size_t>(bih.biClrUsed) * sizeof(RGBQUAD);
    const size_t pixel_offset = header_bytes + mask_bytes + color_table_bytes;

    const size_t src_stride = ((static_cast<size_t>(w) * bih.biBitCount + 31) / 32) * 4;
    const uint64_t required_pixel_bytes = static_cast<uint64_t>(src_stride) * static_cast<uint64_t>(h);
    if (required_pixel_bytes > static_cast<uint64_t>(dib_len - pixel_offset)) return false;

    bool custom_bitfields = false;
    uint32_t r_mask = 0x00FF0000U;
    uint32_t g_mask = 0x0000FF00U;
    uint32_t b_mask = 0x000000FFU;
    uint32_t a_mask = 0xFF000000U;
    if (bih.biCompression == BI_BITFIELDS) {
        if (bih.biSize == sizeof(BITMAPINFOHEADER)) {
            std::memcpy(&r_mask, dib_data + sizeof(BITMAPINFOHEADER), sizeof(uint32_t));
            std::memcpy(&g_mask, dib_data + sizeof(BITMAPINFOHEADER) + 4, sizeof(uint32_t));
            std::memcpy(&b_mask, dib_data + sizeof(BITMAPINFOHEADER) + 8, sizeof(uint32_t));
            a_mask = 0;
        } else if (bih.biSize >= 52) {
            std::memcpy(&r_mask, dib_data + 40, sizeof(uint32_t));
            std::memcpy(&g_mask, dib_data + 44, sizeof(uint32_t));
            std::memcpy(&b_mask, dib_data + 48, sizeof(uint32_t));
            if (bih.biSize >= 56) {
                std::memcpy(&a_mask, dib_data + 52, sizeof(uint32_t));
            } else {
                a_mask = 0;
            }
        }
        custom_bitfields = (r_mask != 0x00FF0000U || g_mask != 0x0000FF00U || b_mask != 0x000000FFU);
    }

    std::vector<uint8_t> bgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    const uint8_t* src_pixels = dib_data + pixel_offset;

    for (int32_t y = 0; y < h; ++y) {
        const int32_t src_y = bottom_up ? (h - 1 - y) : y;
        const uint8_t* srow = src_pixels + static_cast<size_t>(src_y) * src_stride;
        uint8_t* drow = bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        if (bih.biBitCount == 32 && !custom_bitfields) {
            std::memcpy(drow, srow, static_cast<size_t>(w) * 4);
        } else if (bih.biBitCount == 32) {
            for (int32_t x = 0; x < w; ++x) {
                uint32_t px = 0;
                std::memcpy(&px, srow + static_cast<size_t>(x) * 4, sizeof(uint32_t));
                drow[x * 4 + 0] = static_cast<uint8_t>(extract_masked_channel(px, b_mask));
                drow[x * 4 + 1] = static_cast<uint8_t>(extract_masked_channel(px, g_mask));
                drow[x * 4 + 2] = static_cast<uint8_t>(extract_masked_channel(px, r_mask));
                drow[x * 4 + 3] = a_mask ? static_cast<uint8_t>(extract_masked_channel(px, a_mask))
                                         : static_cast<uint8_t>((px >> 24) & 0xFFU);
            }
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
    if (!co.ok()) return false;

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.put()))) || !factory) {
        return false;
    }

    ComPtr<IStream> mem_stream;
    mem_stream.attach(SHCreateMemStream(nullptr, 0));
    if (!mem_stream) return false;

    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;

    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())) ||
        FAILED(encoder->Initialize(mem_stream.get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(frame.put(), nullptr))) {
        return false;
    }

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h))) ||
        FAILED(frame->SetPixelFormat(&fmt)) ||
        FAILED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 4),
                                  static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(frame->Commit()) ||
        FAILED(encoder->Commit())) {
        return false;
    }

    return stream_to_vector(mem_stream.get(), out_png);
}

bool wic_png_to_dibv5(const uint8_t* png_data, size_t png_len, std::vector<uint8_t>& out_dibv5) {
    if (!png_data || png_len == 0 || png_len > std::numeric_limits<UINT>::max()) return false;

    ScopedCoInit co;
    if (!co.ok()) return false;

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.put()))) || !factory) {
        return false;
    }

    ComPtr<IStream> mem_stream;
    mem_stream.attach(SHCreateMemStream(png_data, static_cast<UINT>(png_len)));
    if (!mem_stream) return false;

    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;

    if (FAILED(factory->CreateDecoderFromStream(mem_stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())) ||
        FAILED(factory->CreateFormatConverter(conv.put())) ||
        FAILED(conv->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    UINT w = 0, h = 0;
    if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) {
        return false;
    }

    const UINT stride = w * 4;
    const size_t px_bytes = static_cast<size_t>(stride) * h;
    if (px_bytes > std::numeric_limits<UINT>::max()) return false;

    std::vector<uint8_t> top_down(px_bytes);
    if (FAILED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(px_bytes), top_down.data()))) {
        return false;
    }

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
    return true;
}

} // namespace desklink
