#pragma once

// Minimal PNG encoder for raw PDF image samples. The IDAT holds stored
// (uncompressed) deflate blocks because miniz's deflate is compiled out.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace png {

enum class Color : uint8_t { Gray8, Rgb8, Palette8 };

struct Palette {
  const uint8_t* rgb = nullptr;  // 3 bytes per entry
  uint16_t count = 0;
  int16_t transparentIndex = -1;  // -1 = fully opaque
};

// Encodes `rows` (top-to-bottom, tightly packed, no filter bytes) into a PNG.
// Gray8/Palette8: 1 byte per pixel. Rgb8: 3 bytes per pixel.
// Returns false when the inputs are inconsistent or allocation fails.
bool encode(const uint8_t* pixels, uint32_t width, uint32_t height, Color color, const Palette& palette,
            std::vector<uint8_t>& out);

}  // namespace png
