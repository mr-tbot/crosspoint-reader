#include "MobiToEpub.h"

#include <ChunkList.h>
#include <GrowArray.h>
#include <Logging.h>
#include <Memory.h>
#include <TextBuilder.h>
#include <ZipWriter.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

#include "MobiParser.h"

namespace {

constexpr size_t CHAPTER_SOFT_LIMIT = 160 * 1024;  // split oversized flows at block boundaries
// Hard ceiling: a book whose whole body sits inside one never-closed <div> has
// no block boundary to split at, so the soft limit alone would grow the buffer
// to the entire book and abort() on OOM. At the ceiling we split mid-flow and
// re-open the tag stack in the next chapter.
constexpr size_t CHAPTER_HARD_LIMIT = 320 * 1024;
constexpr size_t CHAPTER_SPLIT_SLACK = 16 * 1024;
constexpr size_t MAX_TAG_NAME = 64;
constexpr size_t MAX_ATTR_NAME = 64;
constexpr size_t MAX_ATTR_VALUE = 512;
// Deeper nesting is flattened: each open tag costs a stack entry and a closing tag.
constexpr size_t MAX_OPEN_TAGS = 64;
constexpr size_t PROGRESS_STEP_BYTES = 64 * 1024;
// Card reads between progress reports: a short chapter can reference hundreds of large image
// records (a comic), and a long comment or tag reads text records with no output. Each record
// lookup also counts RECORD_LOOKUP_COST for the seek.
constexpr size_t IO_PER_REPORT = PROGRESS_IO_BYTES;
constexpr size_t RECORD_LOOKUP_COST = 4096;
// Text decompressed between reports, however far the tidy pass has moved.
constexpr size_t TEXT_PER_REPORT = 64 * 1024;
// Image records are copied into the EPUB in pieces of this size.
constexpr size_t IMAGE_COPY_BYTES = 8 * 1024;
// Distinct images stored per book (as PdfToEpub): each costs a ZIP entry, a manifest
// line and a name, and records number up to 65535. Later images are left out.
constexpr size_t MAX_IMAGES = 2000;

// ---------------------------------------------------------------------------
// Entities: named -> Unicode codepoint. Unknown names are emitted as literal
// "&amp;name;" so no text is ever lost and expat never sees a bad entity.
struct NamedEntity {
  const char* name;
  uint16_t cp;
};
constexpr NamedEntity ENTITIES[] = {
    {"amp", '&'},     {"lt", '<'},      {"gt", '>'},     {"quot", '"'},    {"apos", '\''},   {"nbsp", 160},
    {"iexcl", 161},   {"cent", 162},    {"pound", 163},  {"curren", 164},  {"yen", 165},     {"brvbar", 166},
    {"sect", 167},    {"uml", 168},     {"copy", 169},   {"ordf", 170},    {"laquo", 171},   {"not", 172},
    {"shy", 173},     {"reg", 174},     {"macr", 175},   {"deg", 176},     {"plusmn", 177},  {"sup2", 178},
    {"sup3", 179},    {"acute", 180},   {"micro", 181},  {"para", 182},    {"middot", 183},  {"cedil", 184},
    {"sup1", 185},    {"ordm", 186},    {"raquo", 187},  {"frac14", 188},  {"frac12", 189},  {"frac34", 190},
    {"iquest", 191},  {"Agrave", 192},  {"Aacute", 193}, {"Acirc", 194},   {"Atilde", 195},  {"Auml", 196},
    {"Aring", 197},   {"AElig", 198},   {"Ccedil", 199}, {"Egrave", 200},  {"Eacute", 201},  {"Ecirc", 202},
    {"Euml", 203},    {"Igrave", 204},  {"Iacute", 205}, {"Icirc", 206},   {"Iuml", 207},    {"ETH", 208},
    {"Ntilde", 209},  {"Ograve", 210},  {"Oacute", 211}, {"Ocirc", 212},   {"Otilde", 213},  {"Ouml", 214},
    {"times", 215},   {"Oslash", 216},  {"Ugrave", 217}, {"Uacute", 218},  {"Ucirc", 219},   {"Uuml", 220},
    {"Yacute", 221},  {"THORN", 222},   {"szlig", 223},  {"agrave", 224},  {"aacute", 225},  {"acirc", 226},
    {"atilde", 227},  {"auml", 228},    {"aring", 229},  {"aelig", 230},   {"ccedil", 231},  {"egrave", 232},
    {"eacute", 233},  {"ecirc", 234},   {"euml", 235},   {"igrave", 236},  {"iacute", 237},  {"icirc", 238},
    {"iuml", 239},    {"eth", 240},     {"ntilde", 241}, {"ograve", 242},  {"oacute", 243},  {"ocirc", 244},
    {"otilde", 245},  {"ouml", 246},    {"divide", 247}, {"oslash", 248},  {"ugrave", 249},  {"uacute", 250},
    {"ucirc", 251},   {"uuml", 252},    {"yacute", 253}, {"thorn", 254},   {"yuml", 255},    {"OElig", 338},
    {"oelig", 339},   {"Scaron", 352},  {"scaron", 353}, {"Yuml", 376},    {"fnof", 402},    {"circ", 710},
    {"tilde", 732},   {"ndash", 8211},  {"mdash", 8212}, {"lsquo", 8216},  {"rsquo", 8217},  {"sbquo", 8218},
    {"ldquo", 8220},  {"rdquo", 8221},  {"bdquo", 8222}, {"dagger", 8224}, {"Dagger", 8225}, {"bull", 8226},
    {"hellip", 8230}, {"permil", 8240}, {"prime", 8242}, {"Prime", 8243},  {"lsaquo", 8249}, {"rsaquo", 8250},
    {"oline", 8254},  {"frasl", 8260},  {"euro", 8364},  {"trade", 8482},  {"minus", 8722},  {"infin", 8734},
    {"ne", 8800},     {"le", 8804},     {"ge", 8805},
};

int lookupEntity(const char* name, size_t len) {
  for (const auto& e : ENTITIES) {
    if (strlen(e.name) == len && memcmp(e.name, name, len) == 0) return e.cp;
  }
  return -1;
}

// cp1252 0x80-0x9F -> Unicode (0 = undefined -> U+FFFD later).
constexpr uint16_t CP1252_HIGH[32] = {8364, 0,    8218, 402,  8222, 8230, 8224, 8225, 710,  8240, 352,
                                      8249, 338,  0,    381,  0,    0,    8216, 8217, 8220, 8221, 8226,
                                      8211, 8212, 732,  8482, 353,  8250, 339,  0,    382,  376};

void appendUtf8(std::string& out, uint32_t cp) {
  // A numeric character reference can name anything. Characters XML 1.0 forbids would stop expat
  // at that point of the chapter, and past U+10FFFF the four-byte branch would be malformed.
  if ((cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r') || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ||
      cp == 0xFFFE || cp == 0xFFFF) {
    cp = 0xFFFD;
  }
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

// XML-escape a codepoint into the chapter buffer.
void appendTextChar(std::string& out, uint32_t cp) {
  switch (cp) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    default:
      appendUtf8(out, cp);
  }
}

// Length of the valid UTF-8 sequence at p, or 0 when it is malformed (bad lead or
// continuation byte, overlong form, surrogate, or past U+10FFFF). expat stops a
// chapter at the first invalid byte, so malformed input becomes U+FFFD instead.
size_t validUtf8Length(const uint8_t* p, const size_t avail) {
  const uint8_t b0 = p[0];
  size_t n;
  uint32_t cp;
  if (b0 >= 0xC2 && b0 <= 0xDF) {
    n = 2;
    cp = b0 & 0x1F;
  } else if (b0 >= 0xE0 && b0 <= 0xEF) {
    n = 3;
    cp = b0 & 0x0F;
  } else if (b0 >= 0xF0 && b0 <= 0xF4) {
    n = 4;
    cp = b0 & 0x07;
  } else {
    return 0;
  }
  if (avail < n) return 0;
  for (size_t k = 1; k < n; k++) {
    if ((p[k] & 0xC0) != 0x80) return 0;
    cp = (cp << 6) | (p[k] & 0x3F);
  }
  if ((n == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) {
    return 0;
  }
  return n;
}

// Title/author carry the same encoding as the body, so they need the same
// decoding: passing UTF-8 bytes through and mapping cp1252 high bytes, rather
// than replacing every non-ASCII byte with U+FFFD.
std::string metadataToXml(const std::string& in, bool isUtf8) {
  std::string out;
  const auto* p = reinterpret_cast<const uint8_t*>(in.data());
  for (size_t i = 0; i < in.size();) {
    const uint8_t u = p[i];
    if (u < 0x80) {
      if (u >= 0x20 || u == '\t') appendTextChar(out, u);
      i++;
    } else if (isUtf8) {
      const size_t n = validUtf8Length(p + i, in.size() - i);
      if (n) {
        out.append(in, i, n);
        i += n;
      } else {
        appendUtf8(out, 0xFFFD);
        i++;
      }
    } else {
      appendUtf8(out, u < 0xA0 ? CP1252_HIGH[u - 0x80] : u);
      i++;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Tag policy

enum class TagKind : uint8_t { Strip, Inline, Block, Void, Image, Anchor, PageBreak };

struct TagRule {
  const char* name;
  TagKind kind;
  const char* rename;  // nullptr = keep name
};

// Whitelist. Anything not listed is stripped (tag dropped, content kept).
constexpr TagRule TAG_RULES[] = {
    {"p", TagKind::Block, nullptr},
    {"h1", TagKind::Block, nullptr},
    {"h2", TagKind::Block, nullptr},
    {"h3", TagKind::Block, nullptr},
    {"h4", TagKind::Block, nullptr},
    {"h5", TagKind::Block, nullptr},
    {"h6", TagKind::Block, nullptr},
    {"div", TagKind::Block, nullptr},
    {"blockquote", TagKind::Block, nullptr},
    {"center", TagKind::Block, "div"},
    {"ul", TagKind::Block, nullptr},
    {"ol", TagKind::Block, nullptr},
    {"li", TagKind::Block, nullptr},
    {"pre", TagKind::Block, "p"},
    {"b", TagKind::Inline, nullptr},
    {"strong", TagKind::Inline, nullptr},
    {"i", TagKind::Inline, nullptr},
    {"em", TagKind::Inline, nullptr},
    {"u", TagKind::Inline, nullptr},
    {"s", TagKind::Inline, nullptr},
    {"strike", TagKind::Inline, "s"},
    {"small", TagKind::Inline, nullptr},
    {"big", TagKind::Inline, "span"},
    {"span", TagKind::Inline, nullptr},
    {"sup", TagKind::Inline, nullptr},
    {"sub", TagKind::Inline, nullptr},
    {"font", TagKind::Inline, "span"},
    {"code", TagKind::Inline, nullptr},
    {"cite", TagKind::Inline, nullptr},
    {"tt", TagKind::Inline, "code"},
    {"br", TagKind::Void, nullptr},
    {"hr", TagKind::Void, nullptr},
    {"img", TagKind::Image, nullptr},
    {"a", TagKind::Anchor, nullptr},
    {"mbp:pagebreak", TagKind::PageBreak, nullptr},
};

const TagRule* findRule(const std::string& name) {
  for (const auto& r : TAG_RULES) {
    if (name == r.name) return &r;
  }
  return nullptr;
}

bool isBlockKind(TagKind k) { return k == TagKind::Block; }

static_assert(sizeof(TAG_RULES) / sizeof(TAG_RULES[0]) <= 256, "open tags are stored as uint8_t rule indices");

// The name a tag is written with.
const char* outputName(const uint8_t rule) {
  return TAG_RULES[rule].rename ? TAG_RULES[rule].rename : TAG_RULES[rule].name;
}

// Image kinds, by the record's first byte: JPEG, PNG and GIF are stored as they are, since the
// reader decodes all three.
struct ImageKind {
  const char* ext;
  const char* media;
};
constexpr ImageKind IMAGE_KINDS[] = {
    {"jpg", "image/jpeg"}, {"png", "image/png"}, {"gif", "image/gif"}, {"bmp", "image/bmp"}};

uint8_t imageKind(const uint8_t first) { return first == 0x89 ? 1 : first == 'G' ? 2 : first == 'B' ? 3 : 0; }

// The alignments the reader honors: the one presentational attribute kept.
constexpr const char* ALIGNMENTS[] = {"center", "right", "left", "justify"};

ConvertResult parserFailure(const MobiParser::Error e) {
  switch (e) {
    case MobiParser::Error::ReadFailed:
      return ConvertResult::ReadFailed;
    case MobiParser::Error::Oom:
      return ConvertResult::NoMemory;
    case MobiParser::Error::Cancelled:
      return ConvertResult::Cancelled;
    default:
      return ConvertResult::Unsupported;
  }
}

// ---------------------------------------------------------------------------

struct EpubBuilder {
  ZipWriter zip;
  MobiParser& mobi;
  std::string chapterBuf;
  // First heading of each chapter, NUL-terminated, in chapter order.
  ChunkList titles;
  // Emitted-tag stack for auto-close: indices into TAG_RULES.
  uint8_t openTags[MAX_OPEN_TAGS] = {};
  size_t openCount = 0;
  std::string pendingHeadingText;  // first heading text of current chapter
  bool inHeading = false;
  int chapterCount = 0;
  bool failed = false;
  ConvertResult failure = ConvertResult::WriteFailed;  // why, once failed is set
  const ConvertProgress& progress;
  int percent = 0;  // last percent reported
  size_t ioSinceReport = 0;
  size_t textSinceReport = 0;

  EpubBuilder(MobiParser& m, const ConvertProgress& p) : mobi(m), progress(p) {}

  // Reports progress now: the caller's chance to cancel, yield and feed the watchdog.
  bool report(const int pct) {
    percent = pct;
    mobi.setProgressPercent(pct);
    ioSinceReport = 0;
    textSinceReport = 0;
    if (progress.report(pct)) return true;
    fail(ConvertResult::Cancelled);
    return false;
  }

  void fail(const ConvertResult why) {
    if (!failed) failure = why;
    failed = true;
  }
  void failZip() { fail(zip.outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed); }

  // recindex -> image stored in the EPUB, as images/img<recindex>.<kind's ext>.
  struct ImgInfo {
    uint16_t recindex;
    uint8_t kind;
  };
  GrowArray<ImgInfo> images;           // in the order they were stored
  GrowArray<uint32_t> byRecindex;      // recindex << 16 | index into images, sorted
  std::unique_ptr<uint8_t[]> noImage;  // bit per recindex: missing, not raster or over the cap
  std::unique_ptr<uint8_t[]> copyBuf;  // IMAGE_COPY_BYTES; with noImage, allocated at the first image

  void markNoImage(const uint16_t recindex) { noImage[recindex >> 3] |= 1u << (recindex & 7); }

  const ImgInfo* ensureImage(uint16_t recindex) {
    if (!noImage) {
      noImage = makeUniqueNoThrow<uint8_t[]>(0x10000 / 8);
      copyBuf = makeUniqueNoThrow<uint8_t[]>(IMAGE_COPY_BYTES);
      if (!noImage || !copyBuf) {
        LOG_ERR("MOBI", "OOM: image index");
        fail(ConvertResult::NoMemory);
        return nullptr;
      }
    }
    if (noImage[recindex >> 3] & (1u << (recindex & 7))) return nullptr;
    size_t lo = 0;
    for (size_t hi = byRecindex.size(); lo < hi;) {
      const size_t mid = (lo + hi) / 2;
      if ((byRecindex[mid] >> 16) < recindex) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (lo < byRecindex.size() && (byRecindex[lo] >> 16) == recindex) return &images[byRecindex[lo] & 0xFFFF];
    if (images.size() >= MAX_IMAGES) {
      LOG_ERR("MOBI", "image cap of %u reached, image recindex %u dropped", (unsigned)MAX_IMAGES, recindex);
      markNoImage(recindex);
      return nullptr;
    }
    uint32_t len = 0;
    uint8_t first = 0;
    if (!mobi.findImage(recindex, len, first)) {
      fail(ConvertResult::ReadFailed);
      return nullptr;
    }
    ioSinceReport += RECORD_LOOKUP_COST;
    if (len == 0) {
      if (ioSinceReport >= IO_PER_REPORT && !report(percent)) return nullptr;
      LOG_ERR("MOBI", "image recindex %u unavailable (missing record or non-raster)", recindex);
      markNoImage(recindex);
      return nullptr;
    }
    const uint8_t kind = imageKind(first);
    if (kind == 3) LOG_ERR("MOBI", "image %u is BMP, which the reader does not decode", recindex);
    char name[40];
    snprintf(name, sizeof(name), "OEBPS/images/img%05u.%s", recindex, IMAGE_KINDS[kind].ext);
    // Copied in pieces: an image record can be a megabyte.
    if (!zip.beginEntry(name)) {
      failZip();
      return nullptr;
    }
    for (uint32_t at = 0; at < len;) {
      const uint32_t n = len - at < IMAGE_COPY_BYTES ? len - at : IMAGE_COPY_BYTES;
      if (!mobi.readImagePart(recindex, at, copyBuf.get(), n)) {
        fail(ConvertResult::ReadFailed);
        return nullptr;
      }
      if (!zip.writeEntry(copyBuf.get(), n)) {
        failZip();
        return nullptr;
      }
      at += n;
      ioSinceReport += n;
      if (ioSinceReport >= IO_PER_REPORT && !report(percent)) return nullptr;
    }
    if (!zip.endEntry()) {
      failZip();
      return nullptr;
    }
    const uint32_t index = static_cast<uint32_t>(images.size());
    if (!images.push({recindex, kind}) || !byRecindex.push(0)) {
      LOG_ERR("MOBI", "OOM: image list");
      fail(ConvertResult::NoMemory);
      return nullptr;
    }
    const size_t last = byRecindex.size() - 1;
    if (lo < last) memmove(&byRecindex[lo + 1], &byRecindex[lo], (last - lo) * sizeof(uint32_t));
    byRecindex[lo] = (uint32_t)recindex << 16 | index;
    return &images[index];
  }

  void addTag(const char* open, const uint8_t rule) {
    chapterBuf += open;
    chapterBuf += outputName(rule);
    chapterBuf += '>';
  }

  // With reopenTags the tags open at the split are opened again, so formatting and nesting
  // survive the cut.
  void openChapter(const bool reopenTags = false) {
    chapterBuf.clear();
    chapterBuf +=
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n<head><title>c</title></head>\n<body>\n";
    pendingHeadingText.clear();
    inHeading = false;
    if (!reopenTags) openCount = 0;
    for (size_t k = 0; k < openCount; k++) addTag("<", openTags[k]);
  }

  bool flushChapter(const bool keepTags = false) {
    if (chapterCount >= 9999) {
      // Never silently drop the tail and then cache it as a good conversion.
      LOG_ERR("MOBI", "more than 9999 chapters");
      fail(ConvertResult::Unsupported);
      return false;
    }
    for (size_t k = openCount; k-- > 0;) addTag("</", openTags[k]);
    chapterBuf += "\n</body>\n</html>\n";
    char name[40];
    snprintf(name, sizeof(name), "OEBPS/chapter%04d.xhtml", chapterCount);
    if (!zip.addFile(name, (const uint8_t*)chapterBuf.data(), chapterBuf.size())) {
      failZip();
      return false;
    }
    if (!titles.append(pendingHeadingText.c_str(), pendingHeadingText.size() + 1)) {
      LOG_ERR("MOBI", "OOM: chapter titles");
      fail(ConvertResult::NoMemory);
      return false;
    }
    chapterCount++;
    openChapter(keepTags);
    // Short chapters can come by the hundred within one step of the text: each is a write.
    return chapterCount % 16 != 0 || report(percent);
  }

  // Chapter has real content beyond the skeleton?
  bool chapterHasContent() const { return chapterBuf.size() > 120; }

  // Split mid-flow when no block boundary has appeared.
  void forceSplit() { flushChapter(true); }
};

// The book text, decompressed one record at a time. It holds the record being read and the one
// before it, so a tag, entity or UTF-8 sequence that crosses a record boundary reads as if the
// text were whole. A position before both (the text after a '&' whose long run of digits ends
// without ';') is decompressed again from the record mark() named.
class TextWindow {
 public:
  TextWindow(MobiParser& m, EpubBuilder& builder) : mobi(m), b(builder) {}

  // Two record buffers of MobiParser::MAX_RECORD_TEXT bytes.
  bool init() {
    for (Rec& r : recs) {
      r.data = makeUniqueNoThrow<uint8_t[]>(MobiParser::MAX_RECORD_TEXT);
      if (!r.data) return false;
    }
    return true;
  }
  void release() {
    for (Rec& r : recs) {
      r.data.reset();
      r.len = 0;
    }
  }

  // The byte at text offset p, or -1 past the end of the text or once the conversion failed.
  int at(const uint32_t p) {
    const uint32_t o = p - cur->start;  // wraps below the record, so one compare covers both sides
    return o < cur->len ? cur->data[o] : slowAt(p);
  }
  // Offset p, which at() just returned, is the lowest any later call asks for.
  void mark(const uint32_t p) {
    const Rec* r = p - cur->start < cur->len ? cur : prev;
    markIndex = r->index;
    markStart = r->start;
  }
  // Text decompressed so far: all of it once at() has returned -1 without a failure.
  uint32_t length() const { return written; }

 private:
  struct Rec {
    std::unique_ptr<uint8_t[]> data;
    uint32_t start = 0;
    uint32_t len = 0;
    uint32_t index = 0;
  };

  int slowAt(const uint32_t p) {
    if (p - prev->start < prev->len) return prev->data[p - prev->start];
    if (b.failed) return -1;
    if (p < cur->start) {
      next = markIndex;
      written = markStart;
      cur->start = markStart;
      cur->len = 0;
      prev->len = 0;
    }
    while (p - cur->start >= cur->len) {
      if (!loadNext()) return -1;
    }
    return cur->data[p - cur->start];
  }

  // Decompresses the next record that has text into the older buffer. False at the end of the
  // text or on a failure.
  bool loadNext() {
    while (next <= mobi.textRecords() && written < mobi.rawTextLength()) {
      Rec* spare = prev;
      const uint32_t index = next++;
      uint32_t n = 0;
      if (!mobi.readTextRecord(static_cast<uint16_t>(index), written, spare->data.get(), n)) {
        LOG_ERR("MOBI", "text record %lu: %s", (unsigned long)index, mobi.errorString());
        b.fail(parserFailure(mobi.error()));
        return false;
      }
      b.ioSinceReport += mobi.recordBytes(static_cast<uint16_t>(index)) + RECORD_LOOKUP_COST;
      b.textSinceReport += n;
      if (n) {
        spare->start = written;
        spare->len = n;
        spare->index = index;
        written += n;
        prev = cur;
        cur = spare;
      }
      if ((b.ioSinceReport >= IO_PER_REPORT || b.textSinceReport >= TEXT_PER_REPORT) && !b.report(b.percent)) {
        return false;
      }
      if (n) return true;
    }
    return false;
  }

  MobiParser& mobi;
  EpubBuilder& b;
  Rec recs[2];
  Rec* cur = &recs[0];
  Rec* prev = &recs[1];
  uint32_t next = 1;     // next text record to decompress
  uint32_t written = 0;  // text offset where it starts
  uint32_t markIndex = 1;
  uint32_t markStart = 0;
};

// One tag, scanned. Only the attributes the output uses are kept.
struct TagScan {
  std::string name;
  std::string attrName;
  std::string attrValue;
  bool closing = false;
  uint32_t recindex = 0;        // the first recindex or src attribute that is a nonzero number
  const char* align = nullptr;  // the first align attribute with a value from ALIGNMENTS
};

void noteAttr(TagScan& tag) {
  if (!tag.recindex && (tag.attrName == "recindex" || tag.attrName == "src")) {
    tag.recindex = (uint32_t)strtoul(tag.attrValue.c_str(), nullptr, 10);
  }
  if (!tag.align && tag.attrName == "align") {
    for (const char* a : ALIGNMENTS) {
      if (tag.attrValue == a) tag.align = a;
    }
  }
}

// Scans the tag starting at the '<' at offset i. Returns the offset past its '>'.
uint32_t parseTag(TextWindow& t, uint32_t i, TagScan& tag) {
  tag.name.clear();
  tag.closing = false;
  tag.recindex = 0;
  tag.align = nullptr;
  i++;  // past '<'
  if (t.at(i) == '/') {
    tag.closing = true;
    i++;
  }
  int c;
  while ((c = t.at(i)) >= 0 && (isalnum(c) || c == ':' || c == '-')) {
    if (tag.name.size() < MAX_TAG_NAME) tag.name += (char)tolower(c);
    i++;
  }
  // Attributes
  while ((c = t.at(i)) >= 0 && c != '>') {
    // A '/' inside a tag ("<hr / >", a URL in a comment) and spaces are skipped; the loop must
    // always advance or it spins forever.
    if (c == '/' || isspace(c)) {
      i++;
      continue;
    }
    tag.attrName.clear();
    tag.attrValue.clear();
    while ((c = t.at(i)) >= 0 && c != '=' && c != '>' && c != '/' && !isspace(c)) {
      if (tag.attrName.size() < MAX_ATTR_NAME) tag.attrName += (char)tolower(c);
      i++;
    }
    if (tag.attrName.empty() && c >= 0 && c != '=' && c != '>') {
      i++;  // junk char — must advance or we spin forever
      continue;
    }
    while ((c = t.at(i)) >= 0 && isspace(c)) i++;
    if (c == '=') {
      i++;
      while ((c = t.at(i)) >= 0 && isspace(c)) i++;
      if (c == '"' || c == '\'') {
        const int q = c;
        i++;
        // An unterminated quote runs to the end of the book; only the first MAX_ATTR_VALUE
        // bytes are kept.
        while ((c = t.at(i)) >= 0 && c != q) {
          if (tag.attrValue.size() < MAX_ATTR_VALUE) tag.attrValue += (char)c;
          i++;
        }
        if (c >= 0) i++;
      } else {
        while ((c = t.at(i)) >= 0 && c != '>' && !isspace(c)) {
          if (tag.attrValue.size() < MAX_ATTR_VALUE) tag.attrValue += (char)c;
          i++;
        }
      }
    }
    if (!tag.attrName.empty()) noteAttr(tag);
  }
  return c >= 0 ? i + 1 : i;
}

// Skips the comment, doctype or processing instruction at offset i ("<!" or "<?"). Returns the
// offset past it, or the end of the text when it never ends.
uint32_t skipDeclaration(TextWindow& t, const uint32_t i) {
  uint32_t j = i + 1;
  int c;
  if (t.at(j) == '!' && t.at(j + 1) == '-' && t.at(j + 2) == '-') {
    // The first "-->" from the '!' on, so "<!-->" is a whole comment.
    while ((c = t.at(j)) >= 0 && !(c == '-' && t.at(j + 1) == '-' && t.at(j + 2) == '>')) j++;
    return c >= 0 ? j + 3 : j;
  }
  while ((c = t.at(j)) >= 0 && c != '>') j++;
  return c >= 0 ? j + 1 : j;
}

}  // namespace

ConvertResult MobiToEpub::convert(const std::string& mobiPath, const std::string& epubPath, const uint32_t bookId,
                                  const ConvertProgress& progress, uint32_t& chapters) {
  MobiParser mobi(mobiPath);
  if (!mobi.load(progress)) {
    LOG_ERR("MOBI", "%s: %s", mobiPath.c_str(), mobi.errorString());
    if (mobi.error() == MobiParser::Error::Encrypted) return ConvertResult::Drm;
    // A read error while loading is a header that could not be read whole.
    return mobi.error() == MobiParser::Error::ReadFailed ? ConvertResult::Unsupported : parserFailure(mobi.error());
  }
  LOG_INF("MOBI", "converting %s (text %lu bytes)", mobiPath.c_str(), (unsigned long)mobi.rawTextLength());

  // The text is read one record at a time (TextWindow), so its length only has to be sane.
  const uint32_t rawLen = mobi.rawTextLength();
  if (rawLen == 0 || rawLen > 24u * 1024 * 1024) {
    LOG_ERR("MOBI", "book text missing or implausibly large (%lu bytes)", (unsigned long)rawLen);
    return ConvertResult::Unsupported;
  }

  // On the heap: with its tag stack and ZIP state it is larger than a stack frame should hold.
  auto builder = makeUniqueNoThrow<EpubBuilder>(mobi, progress);
  if (!builder) return ConvertResult::NoMemory;
  EpubBuilder& b = *builder;
  TextWindow t(mobi, b);
  TagScan tag;
  const std::string titleXml = metadataToXml(mobi.title(), mobi.isUtf8());
  const std::string authorXml = metadataToXml(mobi.author(), mobi.isUtf8());
  tag.name.reserve(MAX_TAG_NAME);
  tag.attrName.reserve(MAX_ATTR_NAME);
  tag.attrValue.reserve(MAX_ATTR_VALUE);
  b.pendingHeadingText.reserve(64);
  // Growing a std::string aborts when memory runs out. The chapter never outgrows this
  // reservation (the split checks below), so proving the room once is enough.
  constexpr size_t CHAPTER_RESERVE = CHAPTER_HARD_LIMIT + CHAPTER_SPLIT_SLACK + 8192;
  if (!t.init() || !makeUniqueNoThrow<char[]>(CHAPTER_RESERVE + 1)) {
    LOG_ERR("MOBI", "OOM: text window and chapter buffer");
    return ConvertResult::NoMemory;
  }
  b.chapterBuf.reserve(CHAPTER_RESERVE);
  if (!b.zip.begin(epubPath.c_str()) || !b.zip.addEpubSkeleton()) {
    LOG_ERR("MOBI", "cannot write EPUB: %s", epubPath.c_str());
    return b.zip.outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed;
  }

  b.openChapter();
  uint32_t i = 0;
  uint32_t nextProgressAt = 0;
  for (;;) {
    const int c = t.at(i);
    if (c < 0 || b.failed) break;
    t.mark(i);
    if (i >= nextProgressAt) {
      if (!b.report(static_cast<int>(static_cast<uint64_t>(i) * 95 / rawLen))) break;
      nextProgressAt = i + PROGRESS_STEP_BYTES;
    }
    // Every output path passes here; one step (a tag, an entity, a closing run of open
    // tags) adds far less than the slack, so the buffer never grows past its reservation.
    if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT + CHAPTER_SPLIT_SLACK) b.forceSplit();
    if (c == '<') {
      // Comments / doctype / PIs: skip entirely.
      const int n1 = t.at(i + 1);
      if (n1 == '!' || n1 == '?') {
        i = skipDeclaration(t, i);
        continue;
      }
      i = parseTag(t, i, tag);
      const TagRule* rule = findRule(tag.name);
      if (!rule) continue;  // stripped tag, content flows through
      const char* outName = outputName(static_cast<uint8_t>(rule - TAG_RULES));

      switch (rule->kind) {
        case TagKind::PageBreak:
          if (b.chapterHasContent()) b.flushChapter();
          break;
        case TagKind::Void:
          if (!tag.closing) {
            b.chapterBuf += "<";
            b.chapterBuf += outName;
            b.chapterBuf += "/>";
          }
          break;
        case TagKind::Image: {
          if (tag.closing) break;
          if (tag.recindex && tag.recindex <= 0xFFFF) {
            const auto* im = b.ensureImage((uint16_t)tag.recindex);
            if (im) {
              char ref[64];
              snprintf(ref, sizeof(ref), "<img src=\"images/img%05u.%s\" alt=\"\"/>", im->recindex,
                       IMAGE_KINDS[im->kind].ext);
              b.chapterBuf += ref;
            }
          }
          break;
        }
        case TagKind::Anchor:
          // Links stripped (filepos targets don't survive conversion); text kept.
          break;
        case TagKind::Inline:
        case TagKind::Block: {
          if (!tag.closing) {
            // Oversized chapter: split before opening a new block.
            if (isBlockKind(rule->kind) && b.chapterBuf.size() > CHAPTER_SOFT_LIMIT && b.openCount == 0) {
              b.flushChapter();
            } else if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT) {
              b.forceSplit();
            }
            // Auto-close a dangling <p> when a new block opens (HTML allows
            // implicit </p>, XHTML doesn't).
            if (isBlockKind(rule->kind) && b.openCount > 0 &&
                strcmp(outputName(b.openTags[b.openCount - 1]), "p") == 0 && strcmp(outName, "p") != 0 &&
                strcmp(outName, "span") != 0) {
              b.chapterBuf += "</p>";
              b.openCount--;
            }
            if (b.openCount >= MAX_OPEN_TAGS) break;
            b.chapterBuf += "<";
            b.chapterBuf += outName;
            if (tag.align) {
              b.chapterBuf += " style=\"text-align:";
              b.chapterBuf += tag.align;
              b.chapterBuf += "\"";
            }
            b.chapterBuf += ">";
            b.openTags[b.openCount++] = static_cast<uint8_t>(rule - TAG_RULES);
            if (outName[0] == 'h' && outName[1] >= '1' && outName[1] <= '6' && b.pendingHeadingText.empty()) {
              b.inHeading = true;
            }
          } else {
            // Close: unwind to the matching tag if present; ignore stray closers.
            size_t found = b.openCount;
            for (size_t k = b.openCount; k-- > 0;) {
              if (strcmp(outputName(b.openTags[k]), outName) == 0) {
                found = k;
                break;
              }
            }
            while (found < b.openCount) b.addTag("</", b.openTags[--b.openCount]);
            if (outName[0] == 'h') b.inHeading = false;
          }
          break;
        }
        case TagKind::Strip:
          break;
      }
      continue;
    }

    // Text content
    if (c == '&') {
      // Entity
      uint32_t j = i + 1;
      if (t.at(j) == '#') {
        j++;
        uint32_t v = 0;
        int d;
        if ((d = t.at(j)) == 'x' || d == 'X') {
          j++;
          while ((d = t.at(j)) >= 0 && isxdigit(d)) {
            v = v * 16 + (isdigit(d) ? d - '0' : (tolower(d) - 'a' + 10));
            j++;
          }
        } else {
          while ((d = t.at(j)) >= 0 && isdigit(d)) {
            v = v * 10 + (uint32_t)(d - '0');
            j++;
          }
        }
        if (d == ';') {
          appendTextChar(b.chapterBuf, v ? v : 0xFFFD);
          i = j + 1;
        } else {
          // Not a reference: the '&' is text, and what follows is read again as text.
          b.chapterBuf += "&amp;";
          i++;
        }
        if (b.inHeading && b.pendingHeadingText.size() < 64) b.pendingHeadingText += '?';
        continue;
      }
      char entity[12];
      size_t nameLen = 0;
      int d;
      while (nameLen < sizeof(entity) && (d = t.at(j + nameLen)) >= 0 && isalnum(d)) entity[nameLen++] = (char)d;
      if (nameLen > 0 && t.at(j + nameLen) == ';') {
        const int ecp = lookupEntity(entity, nameLen);
        if (ecp >= 0) {
          appendTextChar(b.chapterBuf, (uint32_t)ecp);
          if (b.inHeading && b.pendingHeadingText.size() < 64 && ecp < 128 && ecp >= 32)
            b.pendingHeadingText += (char)ecp;
        } else {
          b.chapterBuf += "&amp;";
          b.chapterBuf.append(entity, nameLen);
          b.chapterBuf += ';';
        }
        i = j + nameLen + 1;
        continue;
      }
      b.chapterBuf += "&amp;";
      i++;
      continue;
    }

    const uint8_t uc = (uint8_t)c;
    // Past the hard limit, split at the next space; text without spaces (CJK) splits at the
    // top of the loop once the slack is used up.
    if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT && isspace(uc)) b.forceSplit();

    if (uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r') {
      // C0 controls are not allowed in XML 1.0; PalmDOC padding often leaves NULs.
    } else if (uc < 0x80) {
      appendTextChar(b.chapterBuf, uc);
      if (b.inHeading && b.pendingHeadingText.size() < 64 && uc >= 32) b.pendingHeadingText += (char)uc;
    } else if (mobi.isUtf8()) {
      // Valid sequences pass through untouched; continuation bytes are never '<' or '&'.
      uint8_t seq[4];
      size_t avail = 0;
      for (int d; avail < sizeof(seq) && (d = t.at(i + avail)) >= 0;) seq[avail++] = (uint8_t)d;
      const size_t n = validUtf8Length(seq, avail);
      if (n) {
        b.chapterBuf.append(reinterpret_cast<const char*>(seq), n);
        i += n;
        continue;
      }
      appendUtf8(b.chapterBuf, 0xFFFD);
    } else {
      // cp1252 -> UTF-8
      appendUtf8(b.chapterBuf, uc < 0xA0 ? CP1252_HIGH[uc - 0x80] : uc);
    }
    i++;
  }

  if (!b.failed && t.length() == 0) {
    LOG_ERR("MOBI", "no text: %s", mobi.errorString());
    return parserFailure(mobi.error());
  }
  if (!b.failed && (b.chapterHasContent() || b.chapterCount == 0)) b.flushChapter();
  if (b.failed) {
    LOG_ERR("MOBI", "conversion failed with %d", static_cast<int>(b.failure));
    return b.failure;
  }
  t.release();  // the book text is all written; the package below needs the room
  std::string().swap(b.chapterBuf);

  // 3) Manifest + spine + TOC, streamed into the EPUB (TextBuilder.h): with thousands of
  // chapters each can pass a megabyte.
  // Cover metadata (EXTH 201): reference the cover image if the book has one
  // and it was extracted.
  const EpubBuilder::ImgInfo* cover = nullptr;
  if (mobi.coverRecindex() > 0 && mobi.coverRecindex() <= 0xFFFF) {
    cover = b.ensureImage((uint16_t)mobi.coverRecindex());
    if (b.failed) return b.failure;
  }
  const auto buildOpf = [&](TextSink& opf) {
    char line[128];
    opf.add(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" unique-identifier=\"bookid\" version=\"2.0\">\n"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n");
    opf.add("<dc:title>");
    opf.add(titleXml);
    opf.add("</dc:title>\n<dc:creator>");
    opf.add(authorXml);
    // Derived from the source bytes, not its path, so every device produces the same EPUB.
    snprintf(line, sizeof(line), "</dc:creator>\n<dc:language>en</dc:language>\n<dc:identifier id=\"bookid\">mobi-%08x",
             (unsigned)bookId);
    opf.add(line);
    opf.add("</dc:identifier>\n");
    if (cover) {
      snprintf(line, sizeof(line), "<meta name=\"cover\" content=\"img%05u\"/>\n", (unsigned)cover->recindex);
      opf.add(line);
    }
    opf.add("</metadata>\n<manifest>\n");
    opf.add("<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n");
    for (int c2 = 0; c2 < b.chapterCount; c2++) {
      snprintf(line, sizeof(line),
               "<item id=\"ch%04d\" href=\"chapter%04d.xhtml\" media-type=\"application/xhtml+xml\"/>\n", c2, c2);
      opf.add(line);
    }
    for (size_t k = 0; k < b.images.size(); k++) {
      const EpubBuilder::ImgInfo& im = b.images[k];
      const ImageKind& kind = IMAGE_KINDS[im.kind];
      snprintf(line, sizeof(line), "<item id=\"img%05u\" href=\"images/img%05u.%s\" media-type=\"%s\"/>\n", im.recindex,
               im.recindex, kind.ext, kind.media);
      opf.add(line);
    }
    opf.add("</manifest>\n<spine toc=\"ncx\">\n");
    for (int c2 = 0; c2 < b.chapterCount; c2++) {
      snprintf(line, sizeof(line), "<itemref idref=\"ch%04d\"/>\n", c2);
      opf.add(line);
    }
    opf.add("</spine>\n</package>\n");
  };
  ConvertResult written = writeTextEntry(b.zip, "OEBPS/content.opf", buildOpf, progress, 95);
  if (written != ConvertResult::Ok) {
    LOG_ERR("MOBI", "EPUB write failed: content.opf");
    return written;
  }
  if (!progress.report(97)) return ConvertResult::Cancelled;

  const auto buildNcx = [&](TextSink& ncx) {
    ncx.add(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n<head/>\n<docTitle><text>");
    ncx.add(titleXml);
    ncx.add("</text></docTitle>\n<navMap>\n");
    ChunkList::Reader titles(b.titles);
    std::string escaped;  // one label: at most 64 bytes, five each once escaped
    for (int c2 = 0; c2 < b.chapterCount; c2++) {
      char line[96];
      snprintf(line, sizeof(line), "<navPoint id=\"n%04d\" playOrder=\"%d\"><navLabel><text>", c2, c2 + 1);
      ncx.add(line);
      const char* label = reinterpret_cast<const char*>(titles.peek());
      if (!label || !*label) {
        snprintf(line, sizeof(line), "%d", c2 + 1);  // no words, so no language
        ncx.add(line);
      } else {
        escaped.clear();
        for (const char* ch = label; *ch; ch++) appendTextChar(escaped, (uint8_t)*ch);
        ncx.add(escaped);
      }
      if (label) titles.skip(strlen(label) + 1);
      snprintf(line, sizeof(line), "</text></navLabel><content src=\"chapter%04d.xhtml\"/></navPoint>\n", c2);
      ncx.add(line);
    }
    ncx.add("</navMap>\n</ncx>\n");
  };
  written = writeTextEntry(b.zip, "OEBPS/toc.ncx", buildNcx, progress, 97);
  if (written != ConvertResult::Ok || !b.zip.finish(progress, 98)) {
    LOG_ERR("MOBI", "EPUB write failed: toc.ncx or central directory");
    if (written != ConvertResult::Ok) return written;
    if (b.zip.cancelled()) return ConvertResult::Cancelled;
    b.failZip();
    return b.failure;
  }
  LOG_INF("MOBI", "converted: %d chapters, %u images", b.chapterCount, (unsigned)b.images.size());
  chapters = static_cast<uint32_t>(b.chapterCount);
  return ConvertResult::Ok;
}
