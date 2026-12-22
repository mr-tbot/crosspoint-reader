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

namespace {

struct Layout {
  uint64_t rowBytes;
  uint64_t rawLen;   // zlib payload: one filter byte (0 = None) per scanline, then the row
  size_t idatLen;    // zlib header, stored blocks with a 5-byte header each, adler32
  size_t dataStart;  // offset of the IDAT data
  size_t total;
  bool trns;
};

bool layoutOf(const uint32_t width, const uint32_t height, const Color color, const Palette& palette, Layout& l) {
  if (width == 0 || height == 0) return false;
  if (color == Color::Palette8 && (!palette.rgb || palette.count == 0 || palette.count > 256)) return false;
  l.rowBytes = (uint64_t)width * (color == Color::Rgb8 ? 3 : 1);
  l.rawLen = (l.rowBytes + 1) * height;
  if (l.rawLen > MAX_RAW_BYTES) {
    LOG_ERR("PNG", "image too large: %ux%u", width, height);
    return false;
  }
  l.trns = color == Color::Palette8 && palette.transparentIndex >= 0 && palette.transparentIndex < palette.count;
  const size_t blocks = (size_t)((l.rawLen + STORED_BLOCK_MAX - 1) / STORED_BLOCK_MAX);
  l.idatLen = 2 + (size_t)l.rawLen + blocks * 5 + 4;
  l.dataStart = 8 + (12 + 13) + (color == Color::Palette8 ? 12 + (size_t)palette.count * 3 : 0) +
                (l.trns ? 12 + (size_t)palette.transparentIndex + 1 : 0) + 8;
  l.total = l.dataStart + l.idatLen + 4 + 12;
  return true;
}

// Where raw zlib-payload byte r lands: after the zlib header and the headers of its block
// and every block before it.
size_t rawPos(const Layout& l, const uint64_t r) {
  return l.dataStart + 2 + (size_t)(5 * (r / STORED_BLOCK_MAX + 1) + r);
}

}  // namespace

size_t encodedSize(const uint32_t width, const uint32_t height, const Color color, const Palette& palette) {
  Layout l;
  return layoutOf(width, height, color, palette, l) ? l.total : 0;
}

Result encodeInPlace(uint8_t* buf, const size_t cap, const uint32_t width, const uint32_t height, const Color color,
                     const Palette& palette, size_t& outLen) {
  outLen = 0;
  Layout l;
  if (!buf || !layoutOf(width, height, color, palette, l) || cap < l.total) return Result::BadInput;

  // Rows move to their final place, last byte first. A byte only ever moves up (by the
  // headers in front of it), and by no less than any byte before it, so nothing is
  // overwritten before it has moved.
  for (uint64_t y = height; y-- > 0;) {
    const uint64_t first = y * (l.rowBytes + 1) + 1;  // raw position of the row's first pixel
    uint64_t end = first + l.rowBytes;
    while (end > first) {
      // The part of the row in end's block.
      const uint64_t blockStart = (end - 1) / STORED_BLOCK_MAX * STORED_BLOCK_MAX;
      const uint64_t start = blockStart > first ? blockStart : first;
      memmove(buf + rawPos(l, start), buf + y * l.rowBytes + (start - first), (size_t)(end - start));
      end = start;
    }
  }
  for (uint64_t y = 0; y < height; y++) buf[rawPos(l, y * (l.rowBytes + 1))] = 0;  // filter type None

  Writer w{buf};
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
    if (l.trns) {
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
  uint8_t* idat = beginChunk(w, "IDAT", l.idatLen);
  w.byte(0x78);
  w.byte(0x01);
  uint32_t adler = (uint32_t)MZ_ADLER32_INIT;
  for (uint64_t done = 0; done < l.rawLen;) {
    const size_t len = (size_t)std::min<uint64_t>(l.rawLen - done, STORED_BLOCK_MAX);
    done += len;
    w.byte(done == l.rawLen ? 0x01 : 0x00);
    w.byte((uint8_t)(len & 0xFF));
    w.byte((uint8_t)(len >> 8));
    w.byte((uint8_t)(~len & 0xFF));
    w.byte((uint8_t)((~len >> 8) & 0xFF));
    adler = (uint32_t)mz_adler32(adler, w.p, len);
    w.p += len;  // the block's bytes are already in place
  }
  w.be32(adler);
  endChunk(w, idat);
  chunk(w, "IEND", nullptr, 0);
  outLen = (size_t)(w.p - buf);
  if (outLen != l.total) {
    LOG_ERR("PNG", "internal: wrote %u of %u bytes", (unsigned)outLen, (unsigned)l.total);
    outLen = 0;
    return Result::BadInput;
  }
  return Result::Ok;
}

}  // namespace png
