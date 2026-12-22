#pragma once

// PDF -> EPUB converter. Turns a text-based, unencrypted PDF into a minimal
// reflowed EPUB2 that the EPUB reader opens like any other book.
//
// The extractor parses the xref (classic + 1.5 xref streams), walks the page
// tree, interprets each page's content stream (BT/Tj/TJ/Td/Tm + CTM), decodes
// show strings through /ToUnicode CMaps or simple-font encodings, and reflows
// the positioned runs into paragraphs (line/paragraph breaks from Y deltas,
// hyphen joining, gap-driven spaces). Chapters are 10-page groups.
//
// Image XObjects are emitted in reading order as OEBPS/images/imgNNNN.{jpg,png}
// (see PdfImage), stored once per object number however many pages draw them. A
// PDF with no text but usable images converts to an image-only book, which is
// what a scanned or comic PDF is.

#include <ConvertResult.h>

#include <cstdint>
#include <string>

class PdfToEpub {
 public:
  // Bump whenever the emitted EPUB changes. Synced reading positions are XPaths into
  // this EPUB, so they map exactly only between devices that run the same version.
  static constexpr uint32_t VERSION = 5;

  // Writes the EPUB to epubPath. bookId is written as the package identifier, and
  // chapters receives the number of spine items. On failure epubPath may hold a
  // partial file; the caller removes it.
  static ConvertResult convert(const std::string& pdfPath, const std::string& epubPath, uint32_t bookId,
                               const ConvertProgress& progress, uint32_t& chapters);
};
