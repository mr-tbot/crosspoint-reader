#include <JpegFrame.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>

#include "Epub/converters/JpegToFramebufferConverter.h"
#include "Epub/converters/PngToFramebufferConverter.h"
#include "ImageTest.h"
#include "ScalingJpeg.h"

bool decodeScalarPng(const std::string& path, GfxRenderer& renderer, const RenderConfig& config);
bool decodeScalarJpeg(const std::string& path, GfxRenderer& renderer, const RenderConfig& config);

namespace {
using Bytes = std::vector<uint8_t>;

std::array<uint8_t, 3> rgbPixel(int x, int y) {
  return {static_cast<uint8_t>(x * 17 + y * 31), static_cast<uint8_t>(x * 43 + y * 7),
          static_cast<uint8_t>(x * 11 + y * 53)};
}

void appendBe32(Bytes& bytes, uint32_t value) {
  for (int shift : {24, 16, 8, 0}) bytes.push_back(static_cast<uint8_t>(value >> shift));
}

void appendChunk(Bytes& png, const char* type, const Bytes& data) {
  appendBe32(png, data.size());
  const size_t start = png.size();
  png.insert(png.end(), type, type + 4);
  png.insert(png.end(), data.begin(), data.end());
  appendBe32(png, crc32(0, png.data() + start, 4 + data.size()));
}

Bytes makeRgbPng(int width, int height) {
  Bytes png{137, 'P', 'N', 'G', 13, 10, 26, 10}, header, raw;
  appendBe32(header, width);
  appendBe32(header, height);
  header.insert(header.end(), {8, 2, 0, 0, 0});
  appendChunk(png, "IHDR", header);
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);  // Filter None.
    for (int x = 0; x < width; ++x) {
      const auto pixel = rgbPixel(x, y);
      raw.insert(raw.end(), pixel.begin(), pixel.end());
    }
  }
  if (raw.size() > UINT16_MAX) {
    ADD_FAILURE() << "PNG fixture exceeds one stored DEFLATE block";
    return {};
  }
  const auto size = static_cast<uint16_t>(raw.size());
  const auto inverseSize = static_cast<uint16_t>(~size);
  // zlib header and final stored block; LEN and NLEN are little-endian.
  Bytes compressed{0x78,
                   0x01,
                   0x01,
                   static_cast<uint8_t>(size),
                   static_cast<uint8_t>(size >> 8),
                   static_cast<uint8_t>(inverseSize),
                   static_cast<uint8_t>(inverseSize >> 8)};
  compressed.insert(compressed.end(), raw.begin(), raw.end());
  appendBe32(compressed, adler32(1, raw.data(), size));
  appendChunk(png, "IDAT", compressed);
  appendChunk(png, "IEND", {});
  return png;
}

struct ScaleCase {
  int width, height;
  float cropX, cropY;
  bool clipScreen;
};

constexpr ScaleCase CASES[] = {
    {25, 19, 0, 0, false},          // 1:1.
    {17, 11, 0, 0, false},          // Fine downscale.
    {41, 29, 0, 0, false},          // Upscale both axes.
    {23, 25, 0.48f, 0.32f, false},  // Cropped upscale with output narrower than the source buffer.
    {9, 31, 0.32f, 0.42f, false},   // Mixed-axis scaling.
    {7, 5, 0.24f, 0.21f, false},    // JPEG coarse scaling plus fine scaling.
    {6, 4, 0, 0, false},            // JPEG 1/4 coarse scale.
    {3, 2, 0, 0, false},            // JPEG 1/8 coarse scale.
    {41, 29, 0.24f, 0.21f, true},   // Right/bottom screen clipping and cache zero-fill.
};

class ImageScalingTest : public ImageTest {
 protected:
  void compare(bool jpeg, bool failRows = false) {
    const char* path = jpeg ? "scale.jpg" : "scale.png";
    AllocationTest::failBytes = 0;
    FileTest::files.erase(config.cachePath);
    resetFrame();
    ASSERT_TRUE(jpeg ? decodeScalarJpeg(path, renderer, config) : decodeScalarPng(path, renderer, config));
    const auto scalarFrame = frame;
    if (renderer.rows == renderer.physicalHeight && config.maxWidth == WIDTH && config.maxHeight == HEIGHT) {
      EXPECT_NE(scalarFrame, initialFrame());
    }
    const bool cached = FileTest::files.contains(config.cachePath);
    ASSERT_TRUE(jpeg || cached);
    const auto scalarCache = cached ? FileTest::files.at(config.cachePath) : Bytes{};
    const size_t stride = (config.maxWidth + 3) / 4;
    if (cached) {
      ASSERT_EQ(scalarCache.size(), 4 + stride * config.maxHeight);
      const auto cachedLevel = [&](int x, int y) {
        return (scalarCache[4 + y * stride + x / 4] >> (6 - 2 * (x % 4))) & 3;
      };
      // Legacy cropped JPEG callbacks can also paint outside the image/cache rectangle.
      if (!jpeg || (config.sourceCropX == 0 && config.sourceCropY == 0)) {
        EXPECT_EQ(scalarFrame, expectedFrame(cachedLevel));
      }
    }

    if (!jpeg) {
      const int left = static_cast<int>(WIDTH * config.sourceCropX / 2);
      const int top = static_cast<int>(HEIGHT * config.sourceCropY / 2);
      const int visibleWidth = WIDTH - 2 * left, visibleHeight = HEIGHT - 2 * top;
      const auto level = [&](int x, int y) {
        const int sx = left + x * visibleWidth / config.maxWidth;
        // PNG keeps the first source row of each downscale bucket.
        const int sy =
            top + (config.maxHeight > visibleHeight ? ((y + 1) * visibleHeight - 1) / config.maxHeight
                                                    : (y * visibleHeight + config.maxHeight - 1) / config.maxHeight);
        const auto pixel = rgbPixel(sx, sy);
        return dither((77 * pixel[0] + 150 * pixel[1] + 29 * pixel[2]) / 256, x, y);
      };
      EXPECT_EQ(scalarFrame, expectedFrame(level));
      EXPECT_EQ(scalarCache, expectedCache([&](int x, int y) {
                  return config.x + x < renderer.getScreenWidth() && config.y + y < renderer.getScreenHeight()
                             ? level(x, y)
                             : 0;
                }));
    }

    const int visibleWidth = std::min(config.maxWidth, renderer.getScreenWidth() - config.x);
    AllocationTest::failBytes = failRows ? 8 * ((visibleWidth + 15) & ~15) + 15 : 0;
    AllocationTest::failures = 0;
    FileTest::files.erase(config.cachePath);
    resetFrame();
    PngToFramebufferConverter png;
    JpegToFramebufferConverter jpg;
    ASSERT_TRUE(jpeg ? jpg.decodeToFramebuffer(path, renderer, config)
                     : png.decodeToFramebuffer(path, renderer, config));
    EXPECT_EQ(AllocationTest::failures, failRows ? 1u : 0u);
    EXPECT_EQ(frame, scalarFrame);
    ASSERT_EQ(FileTest::files.contains(config.cachePath), cached);
    if (cached) expectCache(scalarCache);
    AllocationTest::failBytes = 0;
  }

  void matrix(bool jpeg) {
    FileTest::files[jpeg ? "scale.jpg" : "scale.png"] =
        jpeg ? Bytes(std::begin(SCALING_JPEG), std::end(SCALING_JPEG)) : makeRgbPng(WIDTH, HEIGHT);
    for (const auto& dimensions : CASES) {
      config.maxWidth = dimensions.width;
      config.maxHeight = dimensions.height;
      config.sourceCropX = dimensions.cropX;
      config.sourceCropY = dimensions.cropY;
      for (const auto orientation : {GfxRenderer::Portrait, GfxRenderer::PortraitInverted,
                                     GfxRenderer::LandscapeClockwise, GfxRenderer::LandscapeCounterClockwise}) {
        renderer.orientation = orientation;
        config.x = dimensions.clipScreen ? renderer.getScreenWidth() - 10 : 5;
        config.y = dimensions.clipScreen ? renderer.getScreenHeight() - 9 : 3;
        for (const auto mode : {GfxRenderer::BW, GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
          renderer.mode = mode;
          for (const bool absolute : {false, true}) {
            renderer.absolute = absolute;
            for (const bool strip : {false, true}) {
              renderer.originY = strip ? 9 : 0;
              renderer.rows = strip ? 23 : renderer.physicalHeight;
              SCOPED_TRACE(::testing::Message()
                           << dimensions.width << "x" << dimensions.height << " crop=" << dimensions.cropX << ","
                           << dimensions.cropY << " orientation=" << orientation << " mode=" << mode
                           << " absolute=" << absolute << " strip=" << strip << " clipped=" << dimensions.clipScreen);
              ASSERT_NO_FATAL_FAILURE(compare(jpeg));
            }
          }
        }
      }
    }
  }
};

TEST_F(ImageScalingTest, RgbPngMatchesIndependentSamplingAndDisabledConverter) { matrix(false); }

TEST_F(ImageScalingTest, NonuniformJpegMatchesDisabledConverterAcrossScaleBranches) { matrix(true); }

TEST_F(ImageScalingTest, BilinearJpegClampsAtDecodedBlockStart) {
  FileTest::files["scale.jpg"] = {std::begin(WIDE_JPEG), std::end(WIDE_JPEG)};
  renderer.orientation = GfxRenderer::Portrait;
  renderer.mode = GfxRenderer::GRAYSCALE_LSB;
  renderer.physicalHeight = renderer.rows = 776;  // Clip before the black stripe.
  config.x = config.y = 0;
  config.maxWidth = 792;
  config.maxHeight = 60;

  // At 1.5x, x=768 maps just below source column 512. Reading the previous
  // row's black last pixel instead of clamping drops gray 104 below a dither threshold.
  ASSERT_NO_FATAL_FAILURE(compare(true));
  EXPECT_EQ(frame, expectedFrame([&](int x, int y) { return dither(104, x, y); }));
  expectCache(expectedCache([&](int x, int y) { return x < renderer.getScreenWidth() ? dither(104, x, y) : 0; }));
}

TEST_F(ImageScalingTest, ScaledPortraitScratchOomMatchesDisabledConverters) {
  FileTest::files["scale.png"] = makeRgbPng(WIDTH, HEIGHT);
  FileTest::files["scale.jpg"] = {std::begin(SCALING_JPEG), std::end(SCALING_JPEG)};
  config.maxWidth = 23;
  config.maxHeight = 25;
  config.sourceCropX = 0.48f;
  config.sourceCropY = 0.32f;
  for (const auto orientation : {GfxRenderer::Portrait, GfxRenderer::PortraitInverted}) {
    renderer.orientation = orientation;
    ASSERT_NO_FATAL_FAILURE(compare(false, true));
    ASSERT_NO_FATAL_FAILURE(compare(true, true));
  }
}

// 8x8 CMYK JPEG with an Adobe APP14 marker, the kind print-ready PDFs carry. JPEGDEC
// opens it and draws garbage. PIL: Image.new("CMYK", (8, 8), (0, 0, 0, 160)).save(f, "JPEG", quality=50)
constexpr uint8_t CMYK_JPEG[] = {
    0xff, 0xd8, 0xff, 0xee, 0x00, 0x0e, 0x41, 0x64, 0x6f, 0x62, 0x65, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
    0xdb, 0x00, 0x43, 0x00, 0x10, 0x0b, 0x0c, 0x0e, 0x0c, 0x0a, 0x10, 0x0e, 0x0d, 0x0e, 0x12, 0x11, 0x10, 0x13, 0x18,
    0x28, 0x1a, 0x18, 0x16, 0x16, 0x18, 0x31, 0x23, 0x25, 0x1d, 0x28, 0x3a, 0x33, 0x3d, 0x3c, 0x39, 0x33, 0x38, 0x37,
    0x40, 0x48, 0x5c, 0x4e, 0x40, 0x44, 0x57, 0x45, 0x37, 0x38, 0x50, 0x6d, 0x51, 0x57, 0x5f, 0x62, 0x67, 0x68, 0x67,
    0x3e, 0x4d, 0x71, 0x79, 0x70, 0x64, 0x78, 0x5c, 0x65, 0x67, 0x63, 0xff, 0xc0, 0x00, 0x14, 0x08, 0x00, 0x08, 0x00,
    0x08, 0x04, 0x43, 0x11, 0x00, 0x4d, 0x11, 0x00, 0x59, 0x11, 0x00, 0x4b, 0x11, 0x00, 0xff, 0xc4, 0x00, 0x1f, 0x00,
    0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02,
    0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03,
    0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
    0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1,
    0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a,
    0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
    0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8,
    0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9,
    0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa, 0xff, 0xda, 0x00, 0x0e, 0x04, 0x43, 0x00, 0x4d, 0x00, 0x59, 0x00, 0x4b, 0x00, 0x00, 0x3f, 0x00, 0xf4,
    0x0a, 0xf4, 0x0a, 0xf4, 0x0a, 0xce, 0xaf, 0xff, 0xd9};

TEST_F(ImageScalingTest, CmykJpegIsRefusedWithoutDrawing) {
  FileTest::files["cmyk.jpg"] = {std::begin(CMYK_JPEG), std::end(CMYK_JPEG)};
  ImageDimensions dims{};
  EXPECT_FALSE(JpegToFramebufferConverter::getDimensionsStatic("cmyk.jpg", dims));
  JpegToFramebufferConverter jpg;
  EXPECT_FALSE(jpg.decodeToFramebuffer("cmyk.jpg", renderer, config));
  EXPECT_FALSE(decodeScalarJpeg("cmyk.jpg", renderer, config));
  EXPECT_EQ(frame, initialFrame());
  EXPECT_EQ(FileTest::files.count(config.cachePath), 0u);
}

// A pixel cache written before the 4-component change holds the garbage JPEGDEC drew
// for a CMYK JPEG. It must not be drawn once the converter refuses the JPEG.
TEST_F(ImageScalingTest, PixelCacheFromBeforeTheCacheVersionIsIgnored) {
  FileTest::files["cmyk.jpg"] = {std::begin(CMYK_JPEG), std::end(CMYK_JPEG)};
  FileTest::files["cmyk.pxc"] = expectedCache([](int x, int y) { return (x + y) & 3; });
  ImageBlock block("cmyk.jpg", "", config.maxWidth, config.maxHeight);
  block.render(renderer, config.x, config.y);
  EXPECT_EQ(frame, initialFrame());
  EXPECT_GT(renderer.placeholders, 0u);
}

// SCALING_JPEG without the EOI and its last 38 data bytes: JPEGDEC draws MCU rows 0
// and 1 and stops in row 2. The converter keeps them and draws the rest white, so the
// pixel cache, where rows never drawn read back black, matches the screen.
TEST_F(ImageScalingTest, TruncatedJpegKeepsItsRowsAndDrawsTheRestWhite) {
  FileTest::files["whole.jpg"] = {std::begin(SCALING_JPEG), std::end(SCALING_JPEG)};
  FileTest::files["cut.jpg"] = {std::begin(SCALING_JPEG), std::end(SCALING_JPEG) - 40};
  const size_t stride = (WIDTH + 3) / 4;
  for (const auto mode : {GfxRenderer::BW, GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    SCOPED_TRACE(mode);
    renderer.mode = mode;
    JpegToFramebufferConverter jpg;
    FileTest::files.erase(config.cachePath);
    ASSERT_TRUE(jpg.decodeToFramebuffer("whole.jpg", renderer, config));
    const Bytes whole = FileTest::files.at(config.cachePath);
    FileTest::files.erase(config.cachePath);
    resetFrame();
    ASSERT_TRUE(jpg.decodeToFramebuffer("cut.jpg", renderer, config));
    const Bytes cut = FileTest::files.at(config.cachePath);
    ASSERT_EQ(cut.size(), whole.size());
    EXPECT_TRUE(std::equal(cut.begin(), cut.begin() + 4 + 16 * stride, whole.begin()));  // rows 0-15
    const auto level = [&](int x, int y) { return (cut[4 + y * stride + x / 4] >> (6 - 2 * (x % 4))) & 3; };
    for (int y = 16; y < HEIGHT; ++y)
      for (int x = 0; x < WIDTH; ++x) ASSERT_EQ(level(x, y), 3) << x << "," << y;
    EXPECT_EQ(frame, expectedFrame(level));
  }
}

// JPEG segments for the frame-header tests. The hostile counts come from a review of the
// 4-component change: an Nf over 4 overran JPEGDEC's 4-entry component table inside open().
Bytes segment(uint8_t marker, const Bytes& payload) {
  Bytes out{0xff, marker, static_cast<uint8_t>((payload.size() + 2) >> 8), static_cast<uint8_t>(payload.size() + 2)};
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

// Frame header of SCALING_JPEG's size (25x19) with nf components, all on table 0.
Bytes frameHeader(int nf, int precision = 8, uint8_t marker = 0xc0) {
  Bytes payload{static_cast<uint8_t>(precision), 0, 19, 0, 25, static_cast<uint8_t>(nf)};
  for (int i = 0; i < nf; ++i) payload.insert(payload.end(), {static_cast<uint8_t>(i + 1), 0x11, 0});
  return segment(marker, payload);
}

Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}

// SCALING_JPEG (gray, 25x19) with its frame header replaced by `frames`.
Bytes scalingJpegWith(const Bytes& frames) {
  const Bytes jpeg(std::begin(SCALING_JPEG), std::end(SCALING_JPEG));
  const Bytes own = frameHeader(1);
  const auto at = std::search(jpeg.begin(), jpeg.end(), own.begin(), own.end());
  if (at == jpeg.end()) {
    ADD_FAILURE() << "SCALING_JPEG frame header not found";
    return {};
  }
  Bytes out(jpeg.begin(), at);
  out.insert(out.end(), frames.begin(), frames.end());
  out.insert(out.end(), at + own.size(), jpeg.end());
  return out;
}

TEST_F(ImageScalingTest, FrameHeaderDecidesBeforeJpegdecOpensTheFile) {
  const Bytes exif{'E', 'x', 'i', 'f', 0, 0};
  const struct {
    const char* name;
    Bytes frames;
    bool shown;
  } cases[] = {
      {"gray", frameHeader(1), true},
      {"4 components of 2 bits (8 bits per pixel)", frameHeader(4, 2), false},
      {"4 components of 6 bits (24 bits per pixel)", frameHeader(4, 6), false},
      {"2 components", frameHeader(2), false},
      {"33 components", frameHeader(33), false},
      {"35 components", frameHeader(35), false},
      {"255 components", frameHeader(255), false},
      {"gray, then 4 components of 2 bits", cat({frameHeader(1), frameHeader(4, 2)}), false},
      {"4 components, then gray", cat({frameHeader(4), frameHeader(1)}), true},
      {"33 components, then gray", cat({frameHeader(33), frameHeader(1)}), false},
      {"33 components inside an APP1, then gray", cat({segment(0xe1, cat({exif, frameHeader(33)})), frameHeader(1)}),
       true},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.name);
    FileTest::files["frame.jpg"] = scalingJpegWith(c.frames);
    FileTest::files.erase(config.cachePath);
    resetFrame();
    ImageDimensions dims{};
    EXPECT_EQ(JpegToFramebufferConverter::getDimensionsStatic("frame.jpg", dims), c.shown);
    if (c.shown) {
      EXPECT_EQ(dims.width, WIDTH);
      EXPECT_EQ(dims.height, HEIGHT);
      continue;
    }
    JpegToFramebufferConverter jpg;
    EXPECT_FALSE(jpg.decodeToFramebuffer("frame.jpg", renderer, config));
    EXPECT_FALSE(decodeScalarJpeg("frame.jpg", renderer, config));
    EXPECT_EQ(frame, initialFrame());
    EXPECT_EQ(FileTest::files.count(config.cachePath), 0u);
  }
}

TEST(JpegFrameTest, ReadsTheLastFrameHeaderAndRefusesWhatJpegdecWouldReadOtherwise) {
  const Bytes soi{0xff, 0xd8}, eoi{0xff, 0xd9}, sos = segment(0xda, {1, 1, 0, 0, 0x3f, 0});
  const Bytes app0 = segment(0xe0, {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
  const auto jpeg = [&](std::initializer_list<Bytes> parts) { return cat({soi, cat(parts), sos}); };
  Bytes dqt8 = segment(0xdb, Bytes(65, 1)), dqt16 = segment(0xdb, Bytes(129, 1)), dqtLong = segment(0xdb, Bytes(66, 1));
  dqt8[4] = 0x00;
  dqt16[4] = 0x10;  // 16-bit table
  dqtLong[4] = 0x00;
  const struct {
    const char* name;
    Bytes bytes;
    int expected;
  } cases[] = {
      {"gray", jpeg({app0, frameHeader(1)}), 1},
      {"YCbCr", jpeg({app0, frameHeader(3)}), 3},
      {"CMYK", jpeg({app0, frameHeader(4)}), 4},
      {"no frame header", cat({soi, app0, eoi}), JpegFrame::NO_FRAME},
      {"scan before the frame header", cat({soi, sos, frameHeader(4)}), JpegFrame::NO_FRAME},
      {"frame header, then EOI", cat({soi, frameHeader(3), eoi}), 3},
      {"data after an early EOI", cat({soi, frameHeader(3), eoi, Bytes{0, 4}, frameHeader(33), sos}),
       JpegFrame::MALFORMED},
      {"YCbCr, then CMYK", jpeg({frameHeader(3), frameHeader(4)}), 4},
      {"CMYK, then YCbCr", jpeg({frameHeader(4), frameHeader(3)}), 3},
      {"no components", jpeg({frameHeader(0)}), JpegFrame::MALFORMED},
      {"2 components", jpeg({frameHeader(2)}), 2},
      {"5 components", jpeg({frameHeader(5)}), JpegFrame::MALFORMED},
      {"255 components", jpeg({frameHeader(255)}), JpegFrame::MALFORMED},
      {"255 components, then YCbCr", jpeg({frameHeader(255), frameHeader(3)}), JpegFrame::MALFORMED},
      {"length 8 with 4 components", jpeg({Bytes{0xff, 0xc0, 0, 8, 8, 0, 19, 0, 25, 4}}), JpegFrame::MALFORMED},
      {"length one past 3 components",
       jpeg({segment(0xc0, {8, 0, 19, 0, 25, 3, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0, 0})}), JpegFrame::MALFORMED},
      {"APP1 hides 4 components", jpeg({segment(0xe1, frameHeader(4)), frameHeader(3)}), 3},
      {"DHT, JPG and DAC are not frame headers",
       jpeg({segment(0xc4, Bytes(17, 0)), segment(0xc8, Bytes(15, 4)), segment(0xcc, Bytes(15, 4)), frameHeader(3)}),
       3},
      {"8-bit and 16-bit DQT", jpeg({dqt8, dqt16, frameHeader(3)}), 3},
      {"DQT one byte longer than its table", jpeg({dqtLong, frameHeader(3)}), JpegFrame::MALFORMED},
      {"APP0 length 0", jpeg({Bytes{0xff, 0xe0, 0, 0}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"APP0 length 1", jpeg({Bytes{0xff, 0xe0, 0, 1}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"APP0 past the end", cat({soi, Bytes{0xff, 0xe0, 0xff, 0xff, 'J', 'F'}}), JpegFrame::NO_FRAME},
      {"fill bytes", jpeg({Bytes{0xff, 0xff}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"stray byte", jpeg({app0, Bytes{0}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"RST0", jpeg({Bytes{0xff, 0xd0}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"TEM", jpeg({Bytes{0xff, 0x01}, frameHeader(4)}), JpegFrame::MALFORMED},
      {"no SOI", cat({frameHeader(3), sos}), JpegFrame::MALFORMED},
      {"empty", {}, JpegFrame::MALFORMED},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.name);
    EXPECT_EQ(JpegFrame::fromMemory(c.bytes.data(), c.bytes.size()), c.expected);
  }
  // Every frame header kind counts; C4, C8 and CC are no frame headers (above).
  for (const uint8_t marker : {0xc0, 0xc1, 0xc2, 0xc3, 0xc5, 0xc6, 0xc7, 0xc9, 0xca, 0xcb, 0xcd, 0xce, 0xcf}) {
    SCOPED_TRACE(static_cast<int>(marker));
    const Bytes bytes = jpeg({frameHeader(3), frameHeader(4, 8, marker)});
    EXPECT_EQ(JpegFrame::fromMemory(bytes.data(), bytes.size()), 4);
  }
  // A frame header cut anywhere is malformed; a cut before its marker leaves no frame header.
  const Bytes whole = cat({soi, frameHeader(4)});
  for (size_t n = 2; n <= whole.size(); ++n) {
    SCOPED_TRACE(n);
    const int expected = n <= 3 ? JpegFrame::NO_FRAME : n == whole.size() ? 4 : JpegFrame::MALFORMED;
    EXPECT_EQ(JpegFrame::fromMemory(whole.data(), n), expected);
  }
}
}  // namespace
