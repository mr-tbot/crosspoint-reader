#pragma once

#include <cstdint>
#include <memory>

#include "PdfDoc.h"

// Image XObject extraction for the PDF -> EPUB converter.
//
// Two output paths, both producing bytes the reader's own decoders already
// handle:
//   * /DCTDecode          -> the embedded JPEG passed through byte-for-byte, when
//                            it has 1 or 3 components (the reader's decoder).
//   * raw / Flate samples -> re-encoded as PNG (lib/BookConvert/PngWriter),
//                            for /DeviceGray, /DeviceRGB and /Indexed at 1, 2,
//                            4 or 8 bits per component, plus /ImageMask.
//
// Everything else — JPXDecode, CCITTFaxDecode, LZWDecode, DeviceCMYK, CMYK or
// YCCK JPEGs, Lab, Separation/DeviceN, 16-bit samples, inline BI/ID/EI images —
// is skipped with one log line per format per conversion, as are images over the
// size caps below.
// Whether an image is kept depends only on the file: running out of memory below
// the caps fails the conversion (PdfDoc::failure()) instead of dropping the image.
// /SMask and /Mask transparency is ignored (the target is a 1-bit e-ink panel).
namespace PdfImage {

// Exactly one of jpeg/png is non-empty on success.
struct Decoded {
  ByteBuf jpeg;                    // pass through as image/jpeg
  std::unique_ptr<uint8_t[]> png;  // re-encoded, image/png
  size_t pngLen = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  bool isJpeg() const { return !jpeg.empty(); }
};

// Size caps, the same on every device. The PNG is encoded in place of the 8-bit raster,
// so an image needs about MAX_SAMPLE_BYTES once (plus its encoded stream while it is
// decoded). 3 MB covers a 150 dpi grayscale letter or A4 page; the reader scales images
// down to the screen anyway.
constexpr uint64_t MAX_PIXELS = 16u * 1024 * 1024;
constexpr uint64_t MAX_SAMPLE_BYTES = 3u * 1024 * 1024;
// A JPEG is copied into the EPUB as it is.
constexpr size_t MAX_JPEG_BYTES = 4u * 1024 * 1024;

// Decodes one image XObject. `res` is the resource dict the XObject was invoked
// from — named /ColorSpace entries resolve through it; may be null.
// False = skip this image (already logged); the caller continues the page.
bool decode(PdfDoc& doc, const PdfObj& img, const PdfObj* res, Decoded& out);

// Re-arms the once-per-format skip logging. Called at the start of a conversion
// so the second book of a session still reports why its images were dropped.
void resetSkipLog();

}  // namespace PdfImage
