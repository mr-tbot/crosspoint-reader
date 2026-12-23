#include "PdfToEpub.h"

#include <Logging.h>
#include <Memory.h>
#include <TextBuilder.h>
#include <ZipWriter.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "PdfDoc.h"
#include "PdfFont.h"
#include "PdfImage.h"
#include "PdfText.h"
#include "PdfUtil.h"

namespace {

constexpr uint32_t PAGES_PER_CHAPTER = 10;
constexpr size_t CHAPTER_SPLIT_BYTES = 256 * 1024;
// A chapter closes once it passes CHAPTER_SPLIT_BYTES, so it never outgrows this; the
// buffer is reserved once instead of doubling.
constexpr size_t CHAPTER_RESERVE = CHAPTER_SPLIT_BYTES + PdfText::MAX_PAGE_OUTPUT + 64 * 1024;
constexpr size_t MAX_IMAGES = 2000;
// The first this many images that failed to decode are remembered and not decoded
// again; later failures are decoded again wherever they are drawn.
constexpr size_t MAX_FAILED_IMAGES = 64;

// PDF text string -> UTF-8: UTF-16BE with BOM, else PDFDocEncoding (~latin1).
std::string pdfTextString(const std::string& s) {
  std::string out;
  if (s.size() >= 2 && (uint8_t)s[0] == 0xFE && (uint8_t)s[1] == 0xFF) {
    for (size_t i = 2; i + 1 < s.size(); i += 2) {
      const uint16_t unit = (uint16_t)(((uint8_t)s[i] << 8) | (uint8_t)s[i + 1]);
      pdfUtf16ToUtf8(&unit, 1, out);  // ponytail: surrogate pairs split across calls land as U+FFFD
    }
  } else {
    for (const char c : s) {
      const uint8_t u = (uint8_t)c;
      if (u >= 0x20) pdfAppendUtf8(out, u);
    }
  }
  if (out.size() > 256) {
    // Trim back off any continuation bytes so the cut never lands mid-sequence
    // (a split code point would make the OPF malformed XML).
    size_t end = 256;
    while (end > 0 && ((uint8_t)out[end] & 0xC0) == 0x80) end--;
    out.resize(end);
  }
  return out;
}

bool hasReadableChar(const std::string& s) {
  for (const char c : s) {
    if ((uint8_t)c > 0x20) return true;
  }
  return false;
}

void xmlEscapeInto(std::string& out, const std::string& s) { pdfXmlEscapeAppend(out, s.data(), s.size()); }

// Image sink for PdfText: stores each unique image XObject in the EPUB once and
// appends an <img> reference wherever the content stream draws it. Matches the
// markup mobi/MobiToEpub.cpp emits, which the reader resolves correctly.
struct ImageEmitter {
  struct Entry {
    uint32_t objNum;  // 0 = not an indirect object; never matched for reuse
    uint16_t idx;
    bool jpeg;
  };

  ZipWriter* zip = nullptr;
  std::string* chapter = nullptr;
  std::vector<Entry> entries;
  uint32_t onPage = 0;  // references appended since the caller last zeroed it
  bool truncated = false;
  bool writeFailed = false;
  uint32_t failed[MAX_FAILED_IMAGES] = {};
  size_t failedCount = 0;
  size_t leftOut = 0;  // images that did not decode, the remembered ones once each

  static void trampoline(void* ctx, PdfDoc& doc, const PdfObj& img, uint32_t objNum, const PdfObj* res) {
    static_cast<ImageEmitter*>(ctx)->emit(doc, img, objNum, res);
  }

  void emit(PdfDoc& doc, const PdfObj& img, uint32_t objNum, const PdfObj* res) {
    if (objNum) {
      // ponytail: linear reuse scan, bounded by MAX_IMAGES; a map would cost
      // more heap than the compares are worth at conversion time.
      for (const auto& e : entries) {
        if (e.objNum == objNum) {
          reference(e);
          return;
        }
      }
    }
    if (entries.size() >= MAX_IMAGES) {
      if (!truncated) {
        truncated = true;
        LOG_ERR("PDF", "image cap of %u reached, later images dropped", (unsigned)MAX_IMAGES);
      }
      return;
    }
    for (size_t i = 0; i < failedCount; i++) {
      if (objNum && failed[i] == objNum) return;
    }
    PdfImage::Decoded dec;
    if (!PdfImage::decode(doc, img, res, dec)) {  // decode() logged the reason
      leftOut++;
      if (failedCount < MAX_FAILED_IMAGES) failed[failedCount++] = objNum;
      return;
    }

    const uint16_t idx = (uint16_t)entries.size();
    const bool jpeg = dec.isJpeg();
    const uint8_t* bytes = jpeg ? dec.jpeg.data() : dec.png.get();
    const size_t len = jpeg ? dec.jpeg.size() : dec.pngLen;
    char name[48];
    snprintf(name, sizeof(name), "OEBPS/images/img%04u.%s", (unsigned)idx, jpeg ? "jpg" : "png");
    if (!zip->addFile(name, bytes, len)) {
      LOG_ERR("PDF", "image %u: EPUB write failed", (unsigned)idx);
      writeFailed = true;
      return;
    }
    LOG_INF("PDF", "image %u: %ux%u %s, %u bytes", (unsigned)idx, (unsigned)dec.width, (unsigned)dec.height,
            jpeg ? "jpg" : "png", (unsigned)len);
    entries.push_back({objNum, idx, jpeg});
    reference(entries.back());
  }

  void reference(const Entry& e) {
    char tag[112];
    snprintf(tag, sizeof(tag), "<p style=\"text-align:center\"><img src=\"images/img%04u.%s\" alt=\"\"/></p>\n",
             (unsigned)e.idx, e.jpeg ? "jpg" : "png");
    *chapter += tag;
    onPage++;
  }
};

}  // namespace

ConvertResult PdfToEpub::convert(const std::string& pdfPath, const std::string& epubPath, const uint32_t bookId,
                                 const ConvertProgress& progress, uint32_t& chapterCount) {
  PdfDoc doc;
  const ConvertResult opened = doc.open(pdfPath, progress);
  if (opened != ConvertResult::Ok) return opened;
  const uint32_t pageCount = (uint32_t)doc.pages().size();
  LOG_INF("PDF", "converting %s (%u pages)", pdfPath.c_str(), (unsigned)pageCount);

  auto zip = makeUniqueNoThrow<ZipWriter>();
  if (!zip || !zip->begin(epubPath.c_str()) || !zip->addEpubSkeleton()) {
    LOG_ERR("PDF", "cannot write EPUB: %s", epubPath.c_str());
    return !zip || zip->outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed;
  }
  const auto zipFailure = [&zip] { return zip->outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed; };

  // Chapters: up to 10 PDF pages each, extracted and written one at a time so peak
  // RAM stays at one chapter of text. Text-heavy pages close a chapter early.
  PdfFontCache fonts;
  struct ChapterPages {
    uint32_t first;  // 1-based, inclusive
    uint32_t last;
  };
  std::vector<ChapterPages> chapters;
  chapters.reserve(pageCount / PAGES_PER_CHAPTER + 1);
  bool anyText = false;
  std::string chapterBuf;
  // std::string aborts when it cannot grow: check the room first, with the margin every
  // large buffer leaves (ByteBuf::KEEP_FREE).
  if (!makeUniqueNoThrow<char[]>(CHAPTER_RESERVE + ByteBuf::KEEP_FREE)) {
    LOG_ERR("PDF", "OOM: chapter buffer (%u bytes)", (unsigned)CHAPTER_RESERVE);
    return ConvertResult::NoMemory;
  }
  chapterBuf.reserve(CHAPTER_RESERVE);
  ImageEmitter imgs;
  imgs.zip = zip.get();
  imgs.chapter = &chapterBuf;
  imgs.entries.reserve(32);
  PdfImage::resetSkipLog();
  const PdfText::ImageSink sink{&imgs, &ImageEmitter::trampoline};
  uint32_t chapterFirst = 0;
  for (uint32_t pg = 0; pg < pageCount; pg++) {
    const int percent = static_cast<int>(static_cast<uint64_t>(pg) * 95 / pageCount);
    doc.setProgressPercent(percent);
    if (!progress.report(percent)) return ConvertResult::Cancelled;
    if (pg == chapterFirst) {
      chapterBuf.clear();
      chapterBuf +=
          "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
          "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n<head><title>c</title></head>\n<body>\n";
    }
    bool pageAny = false;
    imgs.onPage = 0;
    PdfText::extractPage(doc, doc.pages()[pg], fonts, chapterBuf, &pageAny, &sink);
    // A read error, a cancel or memory running out mid-page leaves the page incomplete.
    if (doc.failure() != ConvertResult::Ok) return doc.failure();
    if (imgs.writeFailed) return zipFailure();
    if (pageAny) anyText = true;
    if (!pageAny && imgs.onPage == 0) {  // truly empty page: leave a placeholder
      char marker[32];
      snprintf(marker, sizeof(marker), "<p>[%u]</p>\n", (unsigned)(pg + 1));
      chapterBuf += marker;
    }
    if (pg + 1 < pageCount && pg + 1 - chapterFirst < PAGES_PER_CHAPTER && chapterBuf.size() < CHAPTER_SPLIT_BYTES) {
      continue;
    }
    chapterBuf += "</body>\n</html>\n";
    char name[40];
    snprintf(name, sizeof(name), "OEBPS/chapter%04u.xhtml", (unsigned)chapters.size());
    if (!zip->addFile(name, (const uint8_t*)chapterBuf.data(), chapterBuf.size())) {
      LOG_ERR("PDF", "EPUB write failed (SD full?)");
      return zipFailure();
    }
    chapters.push_back({chapterFirst + 1, pg + 1});
    chapterFirst = pg + 1;
  }
  std::string().swap(chapterBuf);  // release the chapter buffer before building the package
  doc.setProgressPercent(95);

  // A document with no text but usable images is a scanned/comic PDF, and those
  // images are renderable — ship the image-only book. Only a document that
  // yields neither is a dead end.
  if (!anyText && imgs.entries.empty()) {
    LOG_ERR("PDF", "no extractable text or images");
    return ConvertResult::Unsupported;
  }

  // Title/author from /Info when readable. Without a title the reader shows the file name.
  std::string title, author;
  {
    PdfObj store;
    if (const PdfObj* t = doc.resolve(doc.info().find("Title"), store); t && t->kind == PdfObj::Kind::String) {
      const std::string decoded = pdfTextString(t->str);
      if (hasReadableChar(decoded)) title = decoded;
    }
    if (const PdfObj* a = doc.resolve(doc.info().find("Author"), store); a && a->kind == PdfObj::Kind::String) {
      const std::string decoded = pdfTextString(a->str);
      if (hasReadableChar(decoded)) author = decoded;
    }
  }
  if (doc.failure() != ConvertResult::Ok) return doc.failure();
  // Manifest + spine, and the TOC: streamed into the EPUB (TextBuilder.h).
  std::string titleXml, authorXml;
  xmlEscapeInto(titleXml, title);
  xmlEscapeInto(authorXml, author);
  const auto buildOpf = [&](TextSink& opf) {
    char line[160];
    opf.add(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" unique-identifier=\"bookid\" version=\"2.0\">\n"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n");
    opf.add("<dc:title>");
    opf.add(titleXml);
    opf.add("</dc:title>\n<dc:creator>");
    opf.add(authorXml);
    // Derived from the source bytes, not its path, so every device produces the same EPUB.
    snprintf(line, sizeof(line), "</dc:creator>\n<dc:language>en</dc:language>\n<dc:identifier id=\"bookid\">pdf-%08x",
             (unsigned)bookId);
    opf.add(line);
    opf.add("</dc:identifier>\n</metadata>\n<manifest>\n");
    opf.add("<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n");
    for (uint32_t ch = 0; ch < chapters.size(); ch++) {
      snprintf(line, sizeof(line),
               "<item id=\"ch%04u\" href=\"chapter%04u.xhtml\" media-type=\"application/xhtml+xml\"/>\n", (unsigned)ch,
               (unsigned)ch);
      opf.add(line);
    }
    for (const auto& e : imgs.entries) {
      snprintf(line, sizeof(line), "<item id=\"img%04u\" href=\"images/img%04u.%s\" media-type=\"image/%s\"/>\n",
               (unsigned)e.idx, (unsigned)e.idx, e.jpeg ? "jpg" : "png", e.jpeg ? "jpeg" : "png");
      opf.add(line);
    }
    opf.add("</manifest>\n<spine toc=\"ncx\">\n");
    for (uint32_t ch = 0; ch < chapters.size(); ch++) {
      snprintf(line, sizeof(line), "<itemref idref=\"ch%04u\"/>\n", (unsigned)ch);
      opf.add(line);
    }
    opf.add("</spine>\n</package>\n");
  };
  ConvertResult written = writeTextEntry(*zip, "OEBPS/content.opf", buildOpf, progress, 95);
  if (written != ConvertResult::Ok) {
    LOG_ERR("PDF", "EPUB write failed: content.opf");
    return written;
  }
  if (!progress.report(97)) return ConvertResult::Cancelled;

  // TOC: one entry per chapter, labeled with its page range (no words, so no language).
  const auto buildNcx = [&](TextSink& ncx) {
    ncx.add(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n<head/>\n<docTitle><text>");
    ncx.add(titleXml);
    ncx.add("</text></docTitle>\n<navMap>\n");
    for (uint32_t ch = 0; ch < chapters.size(); ch++) {
      char line[96];
      snprintf(line, sizeof(line), "<navPoint id=\"n%04u\" playOrder=\"%u\"><navLabel><text>", (unsigned)ch,
               (unsigned)(ch + 1));
      ncx.add(line);
      if (chapters[ch].first == chapters[ch].last) {
        snprintf(line, sizeof(line), "%u", (unsigned)chapters[ch].first);
      } else {
        snprintf(line, sizeof(line), "%u\xE2\x80\x93%u", (unsigned)chapters[ch].first, (unsigned)chapters[ch].last);
      }
      ncx.add(line);
      snprintf(line, sizeof(line), "</text></navLabel><content src=\"chapter%04u.xhtml\"/></navPoint>\n", (unsigned)ch);
      ncx.add(line);
    }
    ncx.add("</navMap>\n</ncx>\n");
  };
  written = writeTextEntry(*zip, "OEBPS/toc.ncx", buildNcx, progress, 97);
  if (written != ConvertResult::Ok || !zip->finish(progress, 98)) {
    LOG_ERR("PDF", "EPUB write failed: toc.ncx or central directory");
    if (written != ConvertResult::Ok) return written;
    return zip->cancelled() ? ConvertResult::Cancelled : zipFailure();
  }
  LOG_INF("PDF", "converted: %u pages -> %u chapters, %u images, %u left out", (unsigned)pageCount,
          (unsigned)chapters.size(), (unsigned)imgs.entries.size(), (unsigned)imgs.leftOut);
  chapterCount = static_cast<uint32_t>(chapters.size());
  return ConvertResult::Ok;
}
