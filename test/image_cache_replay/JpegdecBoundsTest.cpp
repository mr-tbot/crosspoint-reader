// Hostile JPEGs through JPEGDEC's file-callback open(), as both readers call it
// (JpegToFramebufferConverter, JpegToBmpConverter). Built with ASan and UBSan:
// before scripts/jpegdec_patches/0004 to 0008 each case read or wrote outside the
// decoder, hit undefined behavior, did not end, or opened or drew what it must not.
#include <JPEGDEC.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using Bytes = std::vector<uint8_t>;

const Bytes* fileBytes = nullptr;
int readCalls = 0;
// A test's bound on read callbacks: past it the read throws, so a parser loop that
// does not end fails its test instead of hanging the suite.
constexpr int kMaxReadCalls = 1000;
// Reads deliver nothing from this byte on, as after an SD error: the file is longer.
int32_t failReadsFrom = -1;

// The readers' callbacks: reads advance pFile->iPos, and a seek past the end fails.
void* openFile(const char*, int32_t* size) {
  *size = static_cast<int32_t>(fileBytes->size());
  return const_cast<Bytes*>(fileBytes);
}
void closeFile(void*) {}
int32_t readFile(JPEGFILE* f, uint8_t* out, int32_t len) {
  if (++readCalls > kMaxReadCalls) throw std::runtime_error("JPEGDEC kept reading");
  const auto& bytes = *static_cast<const Bytes*>(f->fHandle);
  const int32_t end = failReadsFrom >= 0 ? failReadsFrom : static_cast<int32_t>(bytes.size());
  const int32_t n = std::max<int32_t>(0, std::min<int32_t>(len, end - f->iPos));
  if (n) std::memcpy(out, bytes.data() + f->iPos, n);
  f->iPos += n;
  return n;
}
int32_t seekFile(JPEGFILE* f, int32_t pos) {
  if (pos < 0 || pos > static_cast<int32_t>(static_cast<const Bytes*>(f->fHandle)->size())) return -1;
  f->iPos = pos;
  return pos;
}

// 8-bit gray output of a decode, as the draw callback delivered it.
struct Canvas {
  int width, height;
  Bytes pixels;
  int draws = 0;
  Canvas(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * h, kUntouched) {}
  static constexpr uint8_t kUntouched = 0x5a;
  bool rowUntouched(int y) const {
    for (int x = 0; x < width; ++x)
      if (pixels[static_cast<size_t>(y) * width + x] != kUntouched) return false;
    return true;
  }
};

int draw(JPEGDRAW* d) {
  auto* canvas = static_cast<Canvas*>(d->pUser);
  if (!canvas) return 1;
  ++canvas->draws;
  const auto* px = reinterpret_cast<const uint8_t*>(d->pPixels);
  for (int y = 0; y < d->iHeight && d->y + y < canvas->height; ++y)
    for (int x = 0; x < d->iWidthUsed && d->x + x < canvas->width; ++x)
      canvas->pixels[static_cast<size_t>(d->y + y) * canvas->width + d->x + x] = px[y * d->iWidth + x];
  return 1;
}

Bytes operator+(Bytes a, const Bytes& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

Bytes seg(uint8_t marker, const Bytes& body) {
  const size_t len = body.size() + 2;
  return Bytes{0xff, marker, static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len)} + body;
}

Bytes repeat(uint8_t value, size_t count) { return Bytes(count, value); }

// One Huffman table: class/id byte, 16 code counts, symbols.
Bytes dht(uint8_t classId, const Bytes& counts, const Bytes& symbols) {
  return seg(0xc4, Bytes{classId} + counts + repeat(0, 16 - counts.size()) + symbols);
}

// A valid 8x8 gray baseline JPEG: one 1-bit DC code (category 0) and one 1-bit AC
// code (EOB), so the block is bits 00 and padding. JPEGDEC refuses files under 256
// bytes, hence the comment segment. Tests replace one part.
struct Jpeg {
  Bytes app;
  Bytes pad = seg(0xfe, repeat('x', 300));
  Bytes dqt = seg(0xdb, Bytes{0x00} + repeat(1, 64));
  Bytes sof = seg(0xc0, {8, 0, 8, 0, 8, 1, 1, 0x11, 0});
  Bytes dhtDc = dht(0x00, {1}, {0x00});
  Bytes dhtAc = dht(0x10, {1}, {0x00});
  Bytes sos = seg(0xda, {1, 1, 0x00, 0, 63, 0});
  Bytes data = {0x3f};
  Bytes eoi = {0xff, 0xd9};

  Bytes bytes() const { return Bytes{0xff, 0xd8} + app + pad + dqt + sof + dhtDc + dhtAc + sos + data + eoi; }
};

class JpegdecBounds : public ::testing::Test {
 protected:
  // Heap, as in the readers, so ASan sees accesses past the decoder object.
  std::unique_ptr<JPEGDEC> jpeg = std::make_unique<JPEGDEC>();
  Bytes file;

  int open(Bytes bytes) {
    file = std::move(bytes);
    fileBytes = &file;
    readCalls = 0;
    return jpeg->open("t.jpg", openFile, closeFile, readFile, seekFile, draw);
  }
  int decode(Canvas* canvas = nullptr) {
    jpeg->setPixelType(EIGHT_BIT_GRAYSCALE);
    jpeg->setUserPointer(canvas);
    return jpeg->decode(0, 0, 0);
  }
  void TearDown() override {
    jpeg->close();
    failReadsFrom = -1;
  }
};

// APP1 Exif segment around a little-endian TIFF body.
Bytes exif(const Bytes& tiff) { return seg(0xe1, Bytes{'E', 'x', 'i', 'f', 0, 0} + tiff); }
Bytes le16(unsigned v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }
Bytes le32(uint32_t v) { return le16(v & 0xffff) + le16(v >> 16); }
Bytes tiffHeader(uint32_t ifd0) { return Bytes{'I', 'I', 42, 0} + le32(ifd0); }
Bytes orientationTag(unsigned value) { return le16(274) + le16(3) + le32(1) + le16(value) + le16(0); }

TEST_F(JpegdecBounds, ValidImageOpensAndDecodes) {
  // Also the negative-shift bound: its 1-bit codes shifted by iBitNum-5 < 0.
  ASSERT_EQ(open(Jpeg{}.bytes()), 1);
  EXPECT_EQ(jpeg->getWidth(), 8);
  EXPECT_EQ(decode(), 1);
}

TEST_F(JpegdecBounds, DqtRunningPastTheFileFailsOpen) {
  // The reported overflow: a DQT whose last table is cut short and whose segment
  // runs past the end of the file. The 16-bit length wrapped and the table loop
  // read on past ucFileBuf and out of the decoder.
  const Bytes body = Bytes{0x00} + repeat(1, 64) + Bytes{0x00} + repeat(1, 30);
  Bytes truncated = Bytes{0xff, 0xd8} + Jpeg{}.pad + seg(0xdb, body + repeat(1, 40));
  truncated.resize(truncated.size() - 40);
  EXPECT_EQ(open(truncated), 0);
}

TEST_F(JpegdecBounds, DqtTableLongerThanItsSegmentFailsOpen) {
  Jpeg j;
  j.dqt = seg(0xdb, Bytes{0x00} + repeat(1, 64) + Bytes{0x00} + repeat(1, 30));
  EXPECT_EQ(open(Bytes{0xff, 0xd8} + j.pad + j.dqt), 0);
}

TEST_F(JpegdecBounds, ScanHeaderPastTheFileFailsOpen) {
  // Ls says 8, the file ends 3 bytes short; open() used to succeed on stale bytes.
  Bytes cut = Jpeg{}.bytes();
  const Jpeg j;
  cut.resize(cut.size() - j.eoi.size() - j.data.size() - 3);
  EXPECT_EQ(open(cut), 0);
}

TEST_F(JpegdecBounds, FrameWithoutOneToFourComponentsFailsOpen) {
  Jpeg j;
  j.sof = seg(0xc0, {8, 0, 8, 0, 8, 5, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0, 4, 0x11, 0, 5, 0x11, 0});  // wrote JPCI[4]
  EXPECT_EQ(open(j.bytes()), 0);
  j.sof = seg(0xc0, {8, 0, 8, 0, 8, 0});
  EXPECT_EQ(open(j.bytes()), 0);
  j.sof = seg(0xc0, {8, 0, 8, 0, 8, 3, 1, 0x11, 0});  // specs for 1 of 3 components
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, UnsupportedLumaSamplingFailsOpen) {
  // DecodeJPEG had no MCU size for 1x3 and divided by zero.
  Jpeg j;
  j.sof = seg(0xc0, {8, 0, 8, 0, 8, 3, 1, 0x13, 0, 2, 0x11, 0, 3, 0x11, 0});
  j.sos = seg(0xda, {3, 1, 0x00, 2, 0x00, 3, 0x00, 0, 63, 0});
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, BadScanHeaderFailsOpen) {
  Jpeg j;
  j.sos = seg(0xda, {2, 1, 0x00, 0, 63, 0});  // two components, room for one
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, ScanComponentOutsideTheFrameFailsOpen) {
  Jpeg j;
  j.sos = seg(0xda, {1, 0, 0x00, 0, 63, 0});  // id 0 matched an unused JPCI entry
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, ScanTableAboveOneFailsOpen) {
  Jpeg j;
  j.sos = seg(0xda, {1, 1, 0x02, 0, 63, 0});  // AC table 2 is past usHuffAC
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, ProgressiveFirstScanOtherThanFirstDcPassFailsOpen) {
  Jpeg j;
  j.sof[1] = 0xc2;
  j.sos = seg(0xda, {1, 1, 0x00, 0, 0, 0});
  EXPECT_EQ(open(j.bytes()), 1);
  j.sos = seg(0xda, {1, 1, 0x00, 0, 63, 0});  // JPEGDecodeMCU_P read AC codes past usHuffAC
  EXPECT_EQ(open(j.bytes()), 0);
  j.sos = seg(0xda, {1, 1, 0x00, 0, 0, 0x10});  // a refinement pass shifted by 31 - ulBitOff
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, HuffmanTableIdAboveOneFailsOpen) {
  Jpeg j;
  j.dhtDc = dht(0x03, {1}, {0x00});  // DC table 3 was built past ucHuffDC
  j.sos = seg(0xda, {1, 1, 0x30, 0, 63, 0});
  EXPECT_EQ(open(j.bytes()), 0);
  j = Jpeg{};
  j.dhtDc = dht(0xff, {1}, {0x00});  // shifted 1 by 235
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, OversubscribedDcTableFailsOpen) {
  Jpeg j;
  j.dhtDc = dht(0x00, {200}, repeat(0, 200));  // 200 1-bit codes
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, OversubscribedAcTableFailsOpen) {
  Jpeg j;
  j.dhtAc = dht(0x10, {200}, repeat(0, 200));  // wrote 100 KB past usHuffAC
  EXPECT_EQ(open(j.bytes()), 0);
}

TEST_F(JpegdecBounds, ExifIfdOffsetPastTheBufferIsIgnored) {
  // APP1 first: its length field is at buffer offset 4 and the TIFF body at 12.
  // IFD0 pointed just past the decoder object.
  const size_t pastObject = sizeof(JPEGIMAGE) - offsetof(JPEGIMAGE, ucFileBuf) - 12 + 1;
  Jpeg j;
  j.app = exif(tiffHeader(pastObject) + repeat(0, 8));
  EXPECT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(jpeg->getOrientation(), 0);
}

TEST_F(JpegdecBounds, ExifOffsetWithHighTopByteIsIgnored) {
  Jpeg j;
  j.app = exif(tiffHeader(0x80000008) + repeat(0, 8));  // TIFFLONG overflowed int
  EXPECT_EQ(open(j.bytes()), 1);
}

TEST_F(JpegdecBounds, ExifTagsPastTheSegmentAreNotRead) {
  // Three tags declared, one in the segment; the third came from the next segment.
  Jpeg j;
  j.app = exif(tiffHeader(8) + le16(3) + le16(256) + le16(3) + le32(1) + le32(8));
  j.pad = seg(0xfe, repeat('x', 8) + orientationTag(8) + repeat('x', 280));
  EXPECT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(jpeg->getOrientation(), 0);
}

TEST_F(JpegdecBounds, ExifNextIfdPastTheSegmentIsNotRead) {
  // Big-endian: the next-IFD pointer was read from the following FF FE marker,
  // a negative offset that passed the old check.
  Jpeg j;
  const Bytes tag = {0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 1, 0, 0};  // orientation 1
  j.app = exif(Bytes{'M', 'M', 0, 42, 0, 0, 0, 8} + Bytes{0, 1} + tag);
  EXPECT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(jpeg->getOrientation(), 1);
  EXPECT_EQ(jpeg->hasThumb(), 0);
}

TEST_F(JpegdecBounds, ExifNegativeNextIfdIsIgnored) {
  Jpeg j;
  j.app = exif(tiffHeader(8) + le16(1) + orientationTag(1) + le32(0xfffff000));
  EXPECT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(jpeg->hasThumb(), 0);
}

TEST_F(JpegdecBounds, DecodeStopsWhenTheStreamRunsOut) {
  // 2048x2048 with tables under which zeros and JPEGDEC's own table memory decode:
  // 400 bytes of data, then the bit reader walked past the decoder object. No
  // comment segment, so the buffer past the data holds zeros, not header bytes.
  // A block is one byte here: MCU row 0 (256 blocks) is whole, row 1 ends after
  // 144 blocks. JPEGDEC draws 64 blocks at a time: two of row 1's draws happened.
  Jpeg j;
  j.pad.clear();
  j.sof = seg(0xc0, {8, 8, 0, 8, 0, 1, 1, 0x11, 0});
  j.dhtDc = dht(0x00, {2}, {6, 7});  // no precomputed 0xff magnitudes in the table
  j.dhtAc = dht(0x10, {2}, {0x00, 0x01});
  j.data = repeat(0, 400);
  j.eoi.clear();
  ASSERT_EQ(open(j.bytes()), 1);
  Canvas canvas(2048, 16);
  EXPECT_EQ(decode(&canvas), 1);
  EXPECT_EQ(jpeg->getLastError(), JPEG_DECODE_ERROR);  // ended early
  EXPECT_FALSE(canvas.rowUntouched(7));
  EXPECT_EQ(canvas.draws, 4 + 2);
  for (int y = 8; y < 16; ++y)
    EXPECT_TRUE(std::all_of(canvas.pixels.begin() + y * 2048 + 1024, canvas.pixels.begin() + (y + 1) * 2048,
                            [](uint8_t p) { return p == Canvas::kUntouched; }));
}

Bytes be16(unsigned v) { return {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)}; }

// SOI, a valid SOF0 (the readers' JpegFrame prefilter then accepts the file), an
// APP15 up to offset 4000 and there an APP15 of 2500 bytes, past the end of the
// 6000-byte file. The seek failed, the read returned nothing, and the header walk
// went on over the stale buffer, adding 2500 to the file position each time.
Bytes seekPastTheEndFile(const Bytes& filler) {
  Bytes f = Bytes{0xff, 0xd8} + seg(0xc0, {8, 0, 64, 0, 64, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
  f = f + Bytes{0xff, 0xef} + be16(4000 - f.size() - 2);
  const auto fillTo = [&](size_t size) {
    while (f.size() < size) f = f + filler;
    f.resize(size);
  };
  fillTo(4000);
  f = f + Bytes{0xff, 0xef, 0x09, 0xc2};
  fillTo(6000);
  return f;
}

TEST_F(JpegdecBounds, HeaderSeekPastTheEndFailsOpen) {
  // Zero filler: the position wrapped after about 860,000 seeks. Filler of the same
  // APP15: the walk resynchronized on it each time it wrapped and never ended.
  for (const Bytes& filler : {Bytes{0}, Bytes{0xff, 0xef, 0x09, 0xc2}}) {
    int rc = -1;
    EXPECT_NO_THROW(rc = open(seekPastTheEndFile(filler)));
    EXPECT_EQ(rc, 0);
    EXPECT_LE(readCalls, 3);
  }
}

class BitWriter {
 public:
  void put(uint32_t bits, int count) {
    while (count--) {
      acc = static_cast<uint8_t>(acc << 1 | ((bits >> count) & 1));
      if (++used == 8) {
        out.push_back(acc);
        used = 0;
      }
    }
  }
  size_t bits() const { return out.size() * 8 + used; }
  Bytes finish() {
    while (used) put(1, 1);
    return out;
  }

 private:
  Bytes out;
  uint8_t acc = 0;
  int used = 0;
};

Bytes stuff(const Bytes& data) {
  Bytes out;
  for (const uint8_t b : data) {
    out.push_back(b);
    if (b == 0xff) out.push_back(0);
  }
  return out;
}

// 64x64 gray: 8 MCU rows of 8 blocks, each a small DC step and no AC. Both
// Huffman codes are complete, so any bits decode: a stream cut short went on
// decoding (and drawing) the stale bytes after it.
struct Steps {
  Bytes data;                       // unstuffed
  std::vector<size_t> rowEndBits;   // bits used at the end of each MCU row
};

Steps stepsData() {
  Steps s;
  BitWriter w;
  uint32_t seed = 1;
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 8; ++col) {
      seed = seed * 1103515245 + 12345;
      const int step = static_cast<int>((seed >> 16) % 7) - 3;
      const int size = step == 0 ? 0 : (step == 1 || step == -1) ? 1 : 2;
      w.put(size, 2);  // DC: 2-bit codes for sizes 0-3
      if (size) w.put(step > 0 ? step : step + (1 << size) - 1, size);
      w.put(0, 1);  // AC: EOB
    }
    s.rowEndBits.push_back(w.bits());
  }
  s.data = w.finish();
  return s;
}

Jpeg stepsJpeg(const Bytes& data) {
  Jpeg j;
  j.dqt = seg(0xdb, Bytes{0x00} + repeat(16, 64));
  j.sof = seg(0xc0, {8, 0, 64, 0, 64, 1, 1, 0x11, 0});
  j.dhtDc = dht(0x00, {0, 4}, {0, 1, 2, 3});
  j.dhtAc = dht(0x10, {2}, {0x00, 0x01});  // "0" EOB, "1" a 1-bit coefficient
  j.data = stuff(data);
  return j;
}

TEST_F(JpegdecBounds, TruncatedImageKeepsItsWholeRows) {
  const Steps steps = stepsData();
  Canvas whole(64, 64);
  ASSERT_EQ(open(stepsJpeg(steps.data).bytes()), 1);
  ASSERT_EQ(decode(&whole), 1);
  ASSERT_EQ(jpeg->getLastError(), JPEG_SUCCESS);
  ASSERT_EQ(whole.draws, 8);

  // Cut inside MCU row 4, the EOI with it.
  const size_t cut = (steps.rowEndBits[3] + steps.rowEndBits[4]) / 16;
  ASSERT_GE(cut * 8, steps.rowEndBits[3]);
  ASSERT_LT(cut * 8, steps.rowEndBits[4]);
  Jpeg j = stepsJpeg(Bytes(steps.data.begin(), steps.data.begin() + cut));
  j.eoi.clear();
  Canvas part(64, 64);
  ASSERT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(decode(&part), 1);
  EXPECT_EQ(jpeg->getLastError(), JPEG_DECODE_ERROR);  // ended early
  EXPECT_TRUE(std::equal(part.pixels.begin(), part.pixels.begin() + 32 * 64, whole.pixels.begin()));
  for (int y = 32; y < 64; ++y) EXPECT_TRUE(part.rowUntouched(y)) << "row " << y;
}

TEST_F(JpegdecBounds, ImageCutBeforeItsFirstRowFailsDecode) {
  const Steps steps = stepsData();
  Jpeg j = stepsJpeg(Bytes(steps.data.begin(), steps.data.begin() + steps.rowEndBits[0] / 8 - 1));
  j.eoi.clear();
  Canvas canvas(64, 64);
  ASSERT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(decode(&canvas), 0);
  EXPECT_EQ(jpeg->getLastError(), JPEG_DECODE_ERROR);
  EXPECT_EQ(canvas.draws, 0);
}

// A read that fails in the middle of the file is not the end of the image: the
// data ran out, the file did not. The decode fails, so no caller keeps the part.
TEST_F(JpegdecBounds, ReadErrorMidImageFailsDecode) {
  const Steps steps = stepsData();
  const size_t cut = (steps.rowEndBits[3] + steps.rowEndBits[4]) / 16;
  Jpeg j = stepsJpeg(Bytes(steps.data.begin(), steps.data.begin() + cut));
  j.eoi.clear();
  const Bytes delivered = j.bytes();
  failReadsFrom = static_cast<int32_t>(delivered.size());
  Canvas canvas(64, 64);
  ASSERT_EQ(open(delivered + repeat(0, 1000)), 1);
  EXPECT_EQ(decode(&canvas), 0);
  EXPECT_EQ(jpeg->getLastError(), JPEG_DECODE_ERROR);
}

TEST_F(JpegdecBounds, ExifThumbnailOffsetNearIntMaxIsDefined) {
  // IFD1's JPEG offset (tag 513) of 0x7fffffff: adding the segment's buffer offset
  // to it overflowed int inside open().
  Jpeg j;
  const Bytes ifd1 = le16(2) + le16(256) + le16(4) + le32(1) + le32(160) + le16(513) + le16(4) + le32(1) +
                     le32(0x7fffffff) + le32(0);
  j.app = exif(tiffHeader(8) + le16(1) + orientationTag(1) + le32(26) + ifd1);
  EXPECT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(jpeg->hasThumb(), 1);
}

TEST_F(JpegdecBounds, DcOnlyBlocksWithAHugePredictorDecode) {
  // Four blocks of DC step +32767 and no AC under a DC quantizer of 8000: the
  // DC-only fill multiplied the predictor by the quantizer in int.
  Jpeg j;
  Bytes q = be16(8000);
  for (int i = 1; i < 64; ++i) q = q + be16(1);
  j.dqt = seg(0xdb, Bytes{0x10} + q);
  j.sof = seg(0xc0, {8, 0, 8, 0, 32, 1, 1, 0x11, 0});
  j.dhtDc = dht(0x00, {1}, {15});    // "0": a 15-bit DC step
  j.dhtAc = dht(0x10, {1}, {0x00});  // "0": EOB
  BitWriter w;
  for (int i = 0; i < 4; ++i) {
    w.put(0, 1);
    w.put(0x7fff, 15);
    w.put(0, 1);
  }
  j.data = stuff(w.finish());
  ASSERT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(decode(), 1);
}

TEST_F(JpegdecBounds, LargeAcCoefficientsDecode) {
  // 16-bit quantizers and all 63 AC coefficients at +32767: the scalar IDCT's int
  // products and sums overflowed. (The SIMD IDCTs dequantize in 16 bits.)
  Jpeg j;
  Bytes q;
  for (int i = 0; i < 64; ++i) q = q + be16(8191);
  j.dqt = seg(0xdb, Bytes{0x10} + q);
  j.dhtDc = dht(0x00, {1}, {0x00});
  j.dhtAc = dht(0x10, {2}, {0x0f, 0x00});  // "0": a 15-bit coefficient, "1": EOB
  BitWriter w;
  w.put(0, 1);
  for (int i = 0; i < 63; ++i) {
    w.put(0, 1);
    w.put(0x7fff, 15);
  }
  j.data = stuff(w.finish());
  ASSERT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(decode(), 1);
}
}  // namespace
