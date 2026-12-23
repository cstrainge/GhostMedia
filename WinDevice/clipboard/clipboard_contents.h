#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct HBITMAP__;

namespace ghostmedia::win {

using Bytes = std::vector<uint8_t>;

// Text between apps, with CRLF line ends, and the network, with LF.
Bytes text_to_network(const std::wstring &text);
std::wstring text_from_network(const Bytes &text);

// Throw std::runtime_error if the image cannot be converted.
Bytes png_from_bitmap(HBITMAP__ *bitmap);
// A CF_DIB. What is transparent becomes white, because most apps ignore transparency there.
Bytes dib_from_png(const Bytes &png);

}
