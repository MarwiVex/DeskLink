#pragma once

#include <cstdint>
#include <vector>

namespace desklink {

/**
 * Windows Imaging Component (WIC) helpers for lossless PNG clipboard compression
 * and 32-bit BGRA alpha preservation (CF_DIB / CF_DIBV5 <-> PNG).
 */
bool wic_dib_to_png(const uint8_t* dib_data, size_t dib_len, std::vector<uint8_t>& out_png);
bool wic_png_to_dibv5(const uint8_t* png_data, size_t png_len, std::vector<uint8_t>& out_dibv5);

} // namespace desklink
