#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// The component count of a JPEG, read from its frame header (SOFn) before a decoder
// opens the file. JPEGDEC handles 1 (gray) and 3 (YCbCr) components; it draws 4 (CMYK,
// YCCK) as garbage, and a frame header with more than 4 overruns its 4-entry component
// table while it parses the file. The reader opens a JPEG only when this returns 1 or 3;
// the PDF converter keeps one when it returns 0, 1 or 3.
//
// The walk is strict so that it cannot land on other bytes than JPEGDEC's own walk,
// which follows the same segment lengths up to the first scan (SOS): fill bytes,
// stray bytes, RSTn/SOI/TEM markers, a frame header whose length does not match its
// component count, or a DQT segment whose tables do not fill it exactly make the file
// MALFORMED.
namespace JpegFrame {

constexpr int MALFORMED = -1;  // includes a frame header cut short and a read error
constexpr int NO_FRAME = 0;    // no frame header before the scan or the end of the data

// Nf of the LAST frame header before the first scan, as JPEGDEC takes the last one;
// MALFORMED when any frame header has 0 or more than 4 components.
// read(offset, dst, len) returns true when it read all len bytes; size is the file size.
template <class Read>
int fromReader(Read&& read, const size_t size) {
  uint8_t soi[2];
  if (size < 2 || !read(0, soi, 2) || soi[0] != 0xFF || soi[1] != 0xD8) return MALFORMED;
  int last = NO_FRAME;
  size_t i = 2;
  while (i < size) {
    uint8_t h[4];
    const size_t avail = size - i < 4 ? size - i : 4;
    if (!read(i, h, avail)) return MALFORMED;
    if (h[0] != 0xFF) return MALFORMED;
    if (avail < 2) return last;
    const uint8_t m = h[1];
    if (m == 0xDA) return last;                              // SOS: the headers end here
    if (m == 0xD9) return i + 2 == size ? last : MALFORMED;  // EOI; JPEGDEC would read on
    if (m < 0xC0 || m == 0xFF || (m >= 0xD0 && m <= 0xD8)) return MALFORMED;
    // SOF0-3, 5-7, 9-B, D-F; C4 (DHT), C8 (JPG) and CC (DAC) share the range.
    const bool frame = m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC;
    if (avail < 4) return frame ? MALFORMED : last;
    const size_t len = (size_t)h[2] << 8 | h[3];
    if (len < 2) return MALFORMED;
    if (len > size - i - 2) return frame ? MALFORMED : last;  // the segment runs past the end
    if (frame) {
      uint8_t f[6];  // P, Y, X, Nf
      if (len < 8 || !read(i + 4, f, sizeof(f))) return MALFORMED;
      const int nf = f[5];
      if (nf == 0 || nf > 4 || len != 8 + 3 * (size_t)nf) return MALFORMED;
      last = nf;
    } else if (m == 0xDB) {  // DQT: JPEGDEC reads tables until the length is used up
      const size_t end = i + 2 + len;
      size_t t = i + 4;
      while (t < end) {
        uint8_t pq;
        if (!read(t, &pq, 1)) return MALFORMED;
        t += 1 + ((pq >> 4) ? 128 : 64);
      }
      if (t != end) return MALFORMED;
    }
    i += 2 + len;
  }
  return last;
}

// The same, for a JPEG held in memory.
inline int fromMemory(const uint8_t* p, const size_t n) {
  return fromReader(
      [p, n](size_t ofs, uint8_t* dst, size_t len) {
        if (ofs > n || len > n - ofs) return false;
        memcpy(dst, p + ofs, len);
        return true;
      },
      n);
}

// The same, for an open file (HalFile): seeks and reads it, then leaves it anywhere.
template <class File>
int fromFile(File& f) {
  return fromReader([&f](size_t ofs, uint8_t* dst, size_t len) { return f.seek(ofs) && f.read(dst, len) == (int)len; },
                    f.size());
}

}  // namespace JpegFrame
