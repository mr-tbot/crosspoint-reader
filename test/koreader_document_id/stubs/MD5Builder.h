#pragma once

// Host stand-in for the Arduino MD5Builder (RFC 1321 MD5), for KOReaderDocumentId.
#include <WString.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

class MD5Builder {
 public:
  void begin() {
    h[0] = 0x67452301;
    h[1] = 0xefcdab89;
    h[2] = 0x98badcfe;
    h[3] = 0x10325476;
    total = 0;
    used = 0;
  }
  void add(const char* s) { add(reinterpret_cast<const uint8_t*>(s), strlen(s)); }
  void add(const uint8_t* p, size_t n) {
    total += n;
    while (n--) {
      block[used++] = *p++;
      if (used == 64) {
        transform();
        used = 0;
      }
    }
  }
  void calculate() {
    const uint64_t bits = total * 8;
    const uint8_t pad = 0x80;
    add(&pad, 1);
    const uint8_t zero = 0;
    while (used != 56) add(&zero, 1);
    for (int i = 0; i < 8; i++) {
      const uint8_t b = static_cast<uint8_t>(bits >> (8 * i));
      add(&b, 1);
    }
  }
  String toString() const {
    char out[33];
    for (int i = 0; i < 16; i++)
      snprintf(out + 2 * i, 3, "%02x", static_cast<unsigned>((h[i / 4] >> (8 * (i % 4))) & 0xFF));
    return String(out);
  }

 private:
  static uint32_t rotl(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
  void transform() {
    static constexpr int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                  5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
      m[i] = block[4 * i] | (block[4 * i + 1] << 8) | (block[4 * i + 2] << 16) |
             (static_cast<uint32_t>(block[4 * i + 3]) << 24);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
      uint32_t f;
      int g;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) % 16;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) % 16;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) % 16;
      }
      const uint32_t k = static_cast<uint32_t>(static_cast<uint64_t>(4294967296.0 * fabsSin(i + 1)));
      f += a + k + m[g];
      a = d;
      d = c;
      c = b;
      b += rotl(f, S[i]);
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
  }
  static double fabsSin(int i);

  uint32_t h[4] = {};
  uint8_t block[64] = {};
  uint64_t total = 0;
  size_t used = 0;
};

#include <cmath>
inline double MD5Builder::fabsSin(const int i) { return std::fabs(std::sin(static_cast<double>(i))); }
