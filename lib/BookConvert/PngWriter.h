#pragma once

// Minimal PNG encoder for raw PDF image samples. The IDAT holds stored
// (uncompressed) deflate blocks because miniz's deflate is compiled out.

#include <cstddef>
#include <cstdint>

namespace png {

enum class Color : uint8_t { Gray8, Rgb8, Palette8 };

struct Palette {
  const uint8_t* rgb = nullptr;  // 3 bytes per entry
  uint16_t count = 0;
  int16_t transparentIndex = -1;  // -1 = fully opaque
};

enum class Result : uint8_t { Ok, BadInput, NoMemory };

// Bytes of the PNG encodeInPlace() writes for this image; 0 when it is too large or the
// palette is unusable.
size_t encodedSize(uint32_t width, uint32_t height, Color color, const Palette& palette);

// Encodes the rows at the start of `buf` (top-to-bottom, tightly packed, no filter bytes)
// into a PNG in the same buffer, which must hold encodedSize() bytes: about the raw size
// plus 0.01 %, so the image never needs a second buffer. Gray8/Palette8: 1 byte per pixel.
// Rgb8: 3 bytes per pixel.
Result encodeInPlace(uint8_t* buf, size_t cap, uint32_t width, uint32_t height, Color color, const Palette& palette,
                     size_t& outLen);

}  // namespace png
