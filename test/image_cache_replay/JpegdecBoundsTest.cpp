// Hostile JPEGs through JPEGDEC's file-callback open(), as both readers call it
// (JpegToFramebufferConverter, JpegToBmpConverter). Built with ASan and UBSan:
// before scripts/jpegdec_patches/0004 and 0005 each case read or wrote outside the
// decoder, hit undefined behavior, or opened a file it must refuse.
#include <JPEGDEC.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace {
using Bytes = std::vector<uint8_t>;

const Bytes* fileBytes = nullptr;

// The readers' callbacks: reads advance pFile->iPos, and a seek past the end fails.
void* openFile(const char*, int32_t* size) {
  *size = static_cast<int32_t>(fileBytes->size());
  return const_cast<Bytes*>(fileBytes);
}
void closeFile(void*) {}
int32_t readFile(JPEGFILE* f, uint8_t* out, int32_t len) {
  const auto& bytes = *static_cast<const Bytes*>(f->fHandle);
  const int32_t n = std::max<int32_t>(0, std::min<int32_t>(len, static_cast<int32_t>(bytes.size()) - f->iPos));
  if (n) std::memcpy(out, bytes.data() + f->iPos, n);
  f->iPos += n;
  return n;
}
int32_t seekFile(JPEGFILE* f, int32_t pos) {
  if (pos < 0 || pos > static_cast<int32_t>(static_cast<const Bytes*>(f->fHandle)->size())) return -1;
  f->iPos = pos;
  return pos;
}
int draw(JPEGDRAW*) { return 1; }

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
    return jpeg->open("t.jpg", openFile, closeFile, readFile, seekFile, draw);
  }
  int decode() {
    jpeg->setPixelType(EIGHT_BIT_GRAYSCALE);
    return jpeg->decode(0, 0, 0);
  }
  void TearDown() override { jpeg->close(); }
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
  Jpeg j;
  j.pad.clear();
  j.sof = seg(0xc0, {8, 8, 0, 8, 0, 1, 1, 0x11, 0});
  j.dhtDc = dht(0x00, {2}, {6, 7});  // no precomputed 0xff magnitudes in the table
  j.dhtAc = dht(0x10, {2}, {0x00, 0x01});
  j.data = repeat(0, 400);
  j.eoi.clear();
  ASSERT_EQ(open(j.bytes()), 1);
  EXPECT_EQ(decode(), 0);
  EXPECT_EQ(jpeg->getLastError(), JPEG_DECODE_ERROR);
}
}  // namespace
