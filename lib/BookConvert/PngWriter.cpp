#include "PngWriter.h"

#include <Logging.h>
#include <Memory.h>
#include <MinizConfig.h>

#include <algorithm>
#include <cstring>

namespace png {
namespace {

constexpr size_t STORED_BLOCK_MAX = 65535;
constexpr uint64_t MAX_RAW_BYTES = 32u * 1024 * 1024;

// Appends into a buffer sized in advance; the writes below never exceed it.
struct Writer {
  uint8_t* p;
  void bytes(const void* src, const size_t n) {
    memcpy(p, src, n);
    p += n;
  }
  void byte(const uint8_t b) { *p++ = b; }
  void be32(const uint32_t x) {
    byte((uint8_t)(x >> 24));
    byte((uint8_t)(x >> 16));
    byte((uint8_t)(x >> 8));
    byte((uint8_t)x);
  }
};

// Chunk header now, CRC from the chunk's type and data once they are written.
uint8_t* beginChunk(Writer& w, const char type[4], const size_t len) {
  w.be32((uint32_t)len);
  uint8_t* start = w.p;
  w.bytes(type, 4);
  return start;
}
void endChunk(Writer& w, const uint8_t* start) {
  w.be32((uint32_t)mz_crc32(MZ_CRC32_INIT, start, (size_t)(w.p - start)));
}
void chunk(Writer& w, const char type[4], const uint8_t* data, const size_t len) {
  uint8_t* start = beginChunk(w, type, len);
  if (len) w.bytes(data, len);
  endChunk(w, start);
}

}  // namespace

Result encode(const uint8_t* pixels, uint32_t width, uint32_t height, Color color, const Palette& palette,
              std::unique_ptr<uint8_t[]>& out, size_t& outLen) {
  out.reset();
  outLen = 0;
  if (!pixels || width == 0 || height == 0) return Result::BadInput;
  if (color == Color::Palette8 && (!palette.rgb || palette.count == 0 || palette.count > 256)) return Result::BadInput;

  const uint32_t bytesPerPixel = (color == Color::Rgb8) ? 3 : 1;
  const uint64_t rowBytes = (uint64_t)width * bytesPerPixel;
  // Raw zlib payload: one filter byte (0 = None) per scanline, then the row.
  const uint64_t rawLen = (rowBytes + 1) * height;
  if (rawLen > MAX_RAW_BYTES) {
    LOG_ERR("PNG", "image too large: %ux%u", width, height);
    return Result::BadInput;
  }
  const bool trns =
      color == Color::Palette8 && palette.transparentIndex >= 0 && palette.transparentIndex < palette.count;
  const size_t blocks = (size_t)((rawLen + STORED_BLOCK_MAX - 1) / STORED_BLOCK_MAX);
  // zlib header, stored blocks with a 5-byte header each, adler32.
  const size_t idatLen = 2 + (size_t)rawLen + blocks * 5 + 4;
  const size_t total = 8 + (12 + 13) + (color == Color::Palette8 ? 12 + (size_t)palette.count * 3 : 0) +
                       (trns ? 12 + (size_t)palette.transparentIndex + 1 : 0) + (12 + idatLen) + 12;
  out = makeUniqueNoThrow<uint8_t[]>(total);
  if (!out) {
    LOG_ERR("PNG", "OOM: %u byte PNG", (unsigned)total);
    return Result::NoMemory;
  }
  Writer w{out.get()};

  static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  w.bytes(SIG, sizeof(SIG));

  uint8_t ihdr[13];
  ihdr[0] = (uint8_t)(width >> 24);
  ihdr[1] = (uint8_t)(width >> 16);
  ihdr[2] = (uint8_t)(width >> 8);
  ihdr[3] = (uint8_t)width;
  ihdr[4] = (uint8_t)(height >> 24);
  ihdr[5] = (uint8_t)(height >> 16);
  ihdr[6] = (uint8_t)(height >> 8);
  ihdr[7] = (uint8_t)height;
  ihdr[8] = 8;  // bit depth
  ihdr[9] = (color == Color::Rgb8) ? 2 : (color == Color::Palette8 ? 3 : 0);
  ihdr[10] = 0;  // deflate
  ihdr[11] = 0;  // filter method 0
  ihdr[12] = 0;  // no interlace
  chunk(w, "IHDR", ihdr, sizeof(ihdr));

  if (color == Color::Palette8) {
    chunk(w, "PLTE", palette.rgb, (size_t)palette.count * 3);
    if (trns) {
      // tRNS for an indexed image is one alpha byte per entry, up to and
      // including the transparent one.
      uint8_t* start = beginChunk(w, "tRNS", (size_t)palette.transparentIndex + 1);
      for (int i = 0; i < palette.transparentIndex; i++) w.byte(0xFF);
      w.byte(0x00);
      endChunk(w, start);
    }
  }

  // IDAT: zlib wrapper (0x78 0x01 => deflate, 32K window, no dict; 0x7801 % 31 == 0)
  // around stored deflate blocks, then the adler32 of the raw bytes. Blocks are cut
  // every 65535 raw bytes, independently of row boundaries.
  uint8_t* idat = beginChunk(w, "IDAT", idatLen);
  w.byte(0x78);
  w.byte(0x01);
  uint32_t adler = (uint32_t)MZ_ADLER32_INIT;
  uint64_t left = rawLen;
  uint64_t rawPos = 0;  // position in the virtual stream of (filter byte + row) per row
  while (true) {
    const size_t len = left < STORED_BLOCK_MAX ? (size_t)left : STORED_BLOCK_MAX;
    left -= len;
    w.byte(left == 0 ? 0x01 : 0x00);
    w.byte((uint8_t)(len & 0xFF));
    w.byte((uint8_t)(len >> 8));
    w.byte((uint8_t)(~len & 0xFF));
    w.byte((uint8_t)((~len >> 8) & 0xFF));
    uint8_t* blockStart = w.p;
    for (size_t done = 0; done < len;) {
      const uint64_t y = rawPos / (rowBytes + 1);
      const uint64_t x = rawPos % (rowBytes + 1);
      if (x == 0) {
        w.byte(0);  // filter type None
        done++;
        rawPos++;
        continue;
      }
      const size_t take = (size_t)std::min<uint64_t>(rowBytes + 1 - x, len - done);
      w.bytes(pixels + y * rowBytes + (x - 1), take);
      done += take;
      rawPos += take;
    }
    adler = (uint32_t)mz_adler32(adler, blockStart, len);
    if (left == 0) break;
  }
  w.be32(adler);
  endChunk(w, idat);
  chunk(w, "IEND", nullptr, 0);
  outLen = (size_t)(w.p - out.get());
  if (outLen != total) {
    LOG_ERR("PNG", "internal: wrote %u of %u bytes", (unsigned)outLen, (unsigned)total);
    out.reset();
    outLen = 0;
    return Result::BadInput;
  }
  return Result::Ok;
}

}  // namespace png
