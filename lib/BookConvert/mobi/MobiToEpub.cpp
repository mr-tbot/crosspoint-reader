#include "MobiToEpub.h"

#include <GrowArray.h>
#include <Logging.h>
#include <Memory.h>
#include <TextBuilder.h>
#include <ZipWriter.h>

#include <cctype>
#include <cstring>
#include <string>
#include <vector>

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
// Image I/O between progress reports: a short chapter can reference hundreds of large image
// records (a comic). Each lookup also counts IMAGE_LOOKUP_COST for the seek.
constexpr size_t IMAGE_IO_PER_REPORT = 256 * 1024;
constexpr size_t IMAGE_LOOKUP_COST = 4096;
// Distinct images stored per book (as PdfToEpub): each costs a ZIP entry, a manifest
// line and a name, and records number up to 65535. Later images are left out.
constexpr size_t MAX_IMAGES = 2000;
// ImgInfo slot per recindex: 0 = not looked up yet, NO_IMAGE = missing or not a raster
// record, otherwise index + 1 into images.
constexpr uint16_t NO_IMAGE = 0xFFFF;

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

struct Attr {
  std::string name;
  std::string value;
};

// ---------------------------------------------------------------------------

struct EpubBuilder {
  ZipWriter zip;
  MobiParser& mobi;
  std::string chapterBuf;
  // First heading of each chapter, NUL-terminated one after another: thousands of chapters
  // must not abort on OOM.
  GrowArray<char> titleChars;
  GrowArray<uint32_t> titleStarts;
  std::vector<std::string> openTags;  // emitted-tag stack for auto-close
  std::string pendingHeadingText;     // first heading text of current chapter
  bool inHeading = false;
  int chapterCount = 0;
  bool failed = false;
  ConvertResult failure = ConvertResult::WriteFailed;  // why, once failed is set
  const ConvertProgress& progress;
  int percent = 30;  // last percent reported
  size_t imageIoSinceReport = 0;

  EpubBuilder(MobiParser& m, const ConvertProgress& p) : mobi(m), progress(p) {}

  // Reports progress now: the caller's chance to cancel, yield and feed the watchdog.
  bool report(const int pct) {
    percent = pct;
    imageIoSinceReport = 0;
    if (progress.report(pct)) return true;
    fail(ConvertResult::Cancelled);
    return false;
  }

  void fail(const ConvertResult why) {
    if (!failed) failure = why;
    failed = true;
  }
  void failZip() { fail(zip.outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed); }
  const char* chapterTitle(const size_t i) const { return titleChars.data() + titleStarts[i]; }

  // recindex -> zip-local name. Extension resolved lazily from record bytes
  // (cached), so chapter references and manifest entries agree.
  struct ImgInfo {
    uint16_t recindex;
    std::string name;
    std::string media;
  };
  std::vector<ImgInfo> images;
  std::unique_ptr<uint16_t[]> imageSlot;  // 65536 entries, allocated at the first image

  const ImgInfo* ensureImage(uint16_t recindex) {
    if (!imageSlot) {
      imageSlot = makeUniqueNoThrow<uint16_t[]>(0x10000);
      if (!imageSlot) {
        LOG_ERR("MOBI", "OOM: image index");
        fail(ConvertResult::NoMemory);
        return nullptr;
      }
    }
    const uint16_t slot = imageSlot[recindex];
    if (slot == NO_IMAGE) return nullptr;
    if (slot) return &images[slot - 1u];
    if (images.size() >= MAX_IMAGES) {
      LOG_ERR("MOBI", "image cap of %u reached, image recindex %u dropped", (unsigned)MAX_IMAGES, recindex);
      imageSlot[recindex] = NO_IMAGE;
      return nullptr;
    }
    std::vector<uint8_t> bytes;
    if (!mobi.readImage(recindex, bytes)) {
      fail(ConvertResult::ReadFailed);
      return nullptr;
    }
    imageIoSinceReport += bytes.size() + IMAGE_LOOKUP_COST;
    if (imageIoSinceReport >= IMAGE_IO_PER_REPORT && !report(percent)) return nullptr;
    if (bytes.empty()) {
      LOG_ERR("MOBI", "image recindex %u unavailable (missing record or non-raster)", recindex);
      imageSlot[recindex] = NO_IMAGE;
      return nullptr;
    }
    // JPEG, PNG and GIF are stored as they are; the reader decodes all three.
    const char* ext = "jpg";
    const char* media = "image/jpeg";
    if (bytes[0] == 0x89) {
      ext = "png";
      media = "image/png";
    } else if (bytes[0] == 'G') {
      ext = "gif";
      media = "image/gif";
    } else if (bytes[0] == 'B') {
      ext = "bmp";
      media = "image/bmp";
      LOG_ERR("MOBI", "image %u is BMP, which the reader does not decode", recindex);
    }
    char name[32];
    snprintf(name, sizeof(name), "images/img%05u.%s", recindex, ext);
    if (!zip.addFile((std::string("OEBPS/") + name).c_str(), bytes.data(), bytes.size())) {
      failZip();
      return nullptr;
    }
    images.push_back({recindex, name, media});
    imageSlot[recindex] = static_cast<uint16_t>(images.size());
    return &images.back();
  }

  void openChapter() {
    chapterBuf.clear();
    chapterBuf +=
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n<head><title>c</title></head>\n<body>\n";
    pendingHeadingText.clear();
    inHeading = false;
    openTags.clear();
  }

  void closeAllTags() {
    while (!openTags.empty()) {
      chapterBuf += "</" + openTags.back() + ">";
      openTags.pop_back();
    }
  }

  bool flushChapter() {
    if (chapterCount >= 9999) {
      // Never silently drop the tail and then cache it as a good conversion.
      LOG_ERR("MOBI", "more than 9999 chapters");
      fail(ConvertResult::Unsupported);
      return false;
    }
    closeAllTags();
    chapterBuf += "\n</body>\n</html>\n";
    char name[40];
    snprintf(name, sizeof(name), "OEBPS/chapter%04d.xhtml", chapterCount);
    if (!zip.addFile(name, (const uint8_t*)chapterBuf.data(), chapterBuf.size())) {
      failZip();
      return false;
    }
    const uint32_t start = static_cast<uint32_t>(titleChars.size());
    if (!titleStarts.push(start) || !titleChars.append(pendingHeadingText.c_str(), pendingHeadingText.size() + 1)) {
      LOG_ERR("MOBI", "OOM: chapter titles");
      fail(ConvertResult::NoMemory);
      return false;
    }
    chapterCount++;
    openChapter();
    // Short chapters can come by the hundred within one step of the text: each is a write.
    return chapterCount % 16 != 0 || report(percent);
  }

  // Chapter has real content beyond the skeleton?
  bool chapterHasContent() const { return chapterBuf.size() > 120; }

  // Split mid-flow when no block boundary has appeared: close the open tags,
  // flush, then re-open the same tags in the fresh chapter so formatting and
  // nesting survive the cut.
  void forceSplit() {
    std::vector<std::string> saved = openTags;
    flushChapter();
    for (const auto& t : saved) {
      chapterBuf += "<" + t + ">";
      openTags.push_back(t);
    }
  }
};

// Parses one tag starting at html[i] == '<'. Returns index past '>'.
size_t parseTag(const char* html, size_t len, size_t i, std::string& name, std::vector<Attr>& attrs, bool& closing,
                bool& selfClose) {
  name.clear();
  attrs.clear();
  closing = false;
  selfClose = false;
  i++;  // past '<'
  if (i < len && html[i] == '/') {
    closing = true;
    i++;
  }
  while (i < len && (isalnum((unsigned char)html[i]) || html[i] == ':' || html[i] == '-')) {
    if (name.size() < MAX_TAG_NAME) name += (char)tolower((unsigned char)html[i]);
    i++;
  }
  // Attributes
  while (i < len && html[i] != '>') {
    if (html[i] == '/') {
      // '/' inside a tag: '/>' closes it, a stray '/' (e.g. "<hr / >", a URL in
      // a comment) must still advance or the loop spins forever.
      if (i + 1 < len && html[i + 1] == '>') selfClose = true;
      i++;
      continue;
    }
    if (isspace((unsigned char)html[i])) {
      i++;
      continue;
    }
    Attr a;
    while (i < len && html[i] != '=' && html[i] != '>' && html[i] != '/' && !isspace((unsigned char)html[i])) {
      if (a.name.size() < MAX_ATTR_NAME) a.name += (char)tolower((unsigned char)html[i]);
      i++;
    }
    if (a.name.empty() && i < len && html[i] != '=' && html[i] != '>') {
      i++;  // junk char — must advance or we spin forever
      continue;
    }
    while (i < len && isspace((unsigned char)html[i])) i++;
    if (i < len && html[i] == '=') {
      i++;
      while (i < len && isspace((unsigned char)html[i])) i++;
      if (i < len && (html[i] == '"' || html[i] == '\'')) {
        const char q = html[i++];
        // An unterminated quote would otherwise copy the rest of the book into
        // this string; only the first MAX_ATTR_VALUE bytes are ever used.
        while (i < len && html[i] != q) {
          if (a.value.size() < MAX_ATTR_VALUE) a.value += html[i];
          i++;
        }
        if (i < len) i++;
      } else {
        while (i < len && html[i] != '>' && !isspace((unsigned char)html[i])) {
          if (a.value.size() < MAX_ATTR_VALUE) a.value += html[i];
          i++;
        }
      }
    }
    if (!a.name.empty()) attrs.push_back(std::move(a));
  }
  return i < len ? i + 1 : len;
}

void emitAttrValue(std::string& out, const std::string& v) {
  for (char c : v) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        out += c;
    }
  }
}

}  // namespace

ConvertResult MobiToEpub::convert(const std::string& mobiPath, const std::string& epubPath, const uint32_t bookId,
                                  const ConvertProgress& progress, uint32_t& chapters) {
  MobiParser mobi(mobiPath);
  if (!mobi.load()) {
    LOG_ERR("MOBI", "%s: %s", mobiPath.c_str(), mobi.errorString());
    switch (mobi.error()) {
      case MobiParser::Error::Encrypted:
        return ConvertResult::Drm;
      case MobiParser::Error::Oom:
        return ConvertResult::NoMemory;
      default:
        return ConvertResult::Unsupported;
    }
  }
  LOG_INF("MOBI", "converting %s (text %lu bytes)", mobiPath.c_str(), (unsigned long)mobi.rawTextLength());

  // 1) Decompress the whole HTML stream. On PSRAM boards this large block lands in PSRAM.
  const uint32_t rawLen = mobi.rawTextLength();
  if (rawLen == 0 || rawLen > 24u * 1024 * 1024) {
    LOG_ERR("MOBI", "book text missing or implausibly large (%lu bytes)", (unsigned long)rawLen);
    return ConvertResult::Unsupported;
  }
  auto raw = makeUniqueNoThrow<uint8_t[]>(rawLen);
  if (!raw) {
    LOG_ERR("MOBI", "OOM: book text (%lu bytes)", (unsigned long)rawLen);
    return ConvertResult::NoMemory;
  }
  // Container growth aborts on OOM: prove room for the chapter buffer, one image record
  // (MobiParser caps records at 1 MB) and the package strings before starting.
  constexpr size_t HEADROOM = 2 * 1024 * 1024;
  if (!makeUniqueNoThrow<char[]>(HEADROOM)) {
    LOG_ERR("MOBI", "OOM: conversion headroom (%u bytes)", (unsigned)HEADROOM);
    return ConvertResult::NoMemory;
  }
  bool cancelled = false;
  const uint32_t got = mobi.readRawText(raw.get(), rawLen, progress, &cancelled);
  if (cancelled) return ConvertResult::Cancelled;
  if (got == 0) {
    LOG_ERR("MOBI", "%s", mobi.errorString());
    if (mobi.error() == MobiParser::Error::ReadFailed) return ConvertResult::ReadFailed;
    return mobi.error() == MobiParser::Error::Oom ? ConvertResult::NoMemory : ConvertResult::Unsupported;
  }

  // 2) Tidy + split + write EPUB.
  EpubBuilder b(mobi, progress);
  b.chapterBuf.reserve(CHAPTER_HARD_LIMIT + CHAPTER_SPLIT_SLACK + 8192);
  if (!b.zip.begin(epubPath.c_str()) || !b.zip.addEpubSkeleton()) {
    LOG_ERR("MOBI", "cannot write EPUB: %s", epubPath.c_str());
    return ConvertResult::WriteFailed;
  }

  b.openChapter();
  const char* html = (const char*)raw.get();
  const size_t len = got;
  std::string tagName;
  std::vector<Attr> attrs;

  size_t i = 0;
  size_t nextProgressAt = 0;
  while (i < len && !b.failed) {
    if (i >= nextProgressAt) {
      if (!b.report(30 + static_cast<int>(static_cast<uint64_t>(i) * 65 / len))) return ConvertResult::Cancelled;
      nextProgressAt = i + PROGRESS_STEP_BYTES;
    }
    // Every output path passes here; one step (a tag, an entity, a closing run of open
    // tags) adds far less than the slack, so the buffer never grows past its reservation.
    if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT + CHAPTER_SPLIT_SLACK) b.forceSplit();
    const char c = html[i];
    if (c == '<') {
      bool closing = false, selfClose = false;
      const size_t next = parseTag(html, len, i, tagName, attrs, closing, selfClose);
      // Comments / doctype / PIs: skip entirely.
      if (i + 1 < len && (html[i + 1] == '!' || html[i + 1] == '?')) {
        size_t j = i + 1;
        if (j + 2 < len && html[j] == '!' && html[j + 1] == '-' && html[j + 2] == '-') {
          const char* end = (const char*)memmem(html + j, len - j, "-->", 3);
          i = end ? (size_t)(end - html) + 3 : len;
        } else {
          while (j < len && html[j] != '>') j++;
          i = j < len ? j + 1 : len;
        }
        continue;
      }
      i = next;
      const TagRule* rule = findRule(tagName);
      if (!rule) continue;  // stripped tag, content flows through

      switch (rule->kind) {
        case TagKind::PageBreak:
          if (b.chapterHasContent()) b.flushChapter();
          break;
        case TagKind::Void:
          if (!closing) {
            b.chapterBuf += "<";
            b.chapterBuf += rule->rename ? rule->rename : tagName.c_str();
            b.chapterBuf += "/>";
          }
          break;
        case TagKind::Image: {
          if (closing) break;
          uint32_t recindex = 0;
          for (const auto& a : attrs) {
            if (a.name == "recindex" || a.name == "src") {
              recindex = (uint32_t)strtoul(a.value.c_str(), nullptr, 10);
              if (recindex) break;
            }
          }
          if (recindex && recindex <= 0xFFFF) {
            const auto* im = b.ensureImage((uint16_t)recindex);
            if (im) {
              b.chapterBuf += "<img src=\"";
              b.chapterBuf += im->name;
              b.chapterBuf += "\" alt=\"\"/>";
            }
          }
          break;
        }
        case TagKind::Anchor:
          // Links stripped (filepos targets don't survive conversion); text kept.
          break;
        case TagKind::Inline:
        case TagKind::Block: {
          const char* outName = rule->rename ? rule->rename : tagName.c_str();
          if (!closing) {
            // Oversized chapter: split before opening a new block.
            if (isBlockKind(rule->kind) && b.chapterBuf.size() > CHAPTER_SOFT_LIMIT && b.openTags.empty()) {
              b.flushChapter();
            } else if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT) {
              b.forceSplit();
            }
            // Auto-close a dangling <p> when a new block opens (HTML allows
            // implicit </p>, XHTML doesn't).
            if (isBlockKind(rule->kind) && !b.openTags.empty() && b.openTags.back() == "p" &&
                strcmp(outName, "p") != 0 && strcmp(outName, "span") != 0) {
              b.chapterBuf += "</p>";
              b.openTags.pop_back();
            }
            if (b.openTags.size() >= MAX_OPEN_TAGS) break;
            b.chapterBuf += "<";
            b.chapterBuf += outName;
            // Alignment is the one presentational attr the reader honors.
            for (const auto& a : attrs) {
              if (a.name == "align" &&
                  (a.value == "center" || a.value == "right" || a.value == "left" || a.value == "justify")) {
                b.chapterBuf += " style=\"text-align:";
                emitAttrValue(b.chapterBuf, a.value);
                b.chapterBuf += "\"";
                break;
              }
            }
            b.chapterBuf += ">";
            b.openTags.push_back(outName);
            if (outName[0] == 'h' && outName[1] >= '1' && outName[1] <= '6' && b.pendingHeadingText.empty()) {
              b.inHeading = true;
            }
          } else {
            // Close: unwind to the matching tag if present; ignore stray closers.
            int found = -1;
            for (int k = (int)b.openTags.size() - 1; k >= 0; k--) {
              if (b.openTags[k] == outName) {
                found = k;
                break;
              }
            }
            if (found >= 0) {
              while ((int)b.openTags.size() > found) {
                b.chapterBuf += "</" + b.openTags.back() + ">";
                b.openTags.pop_back();
              }
            }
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
      size_t j = i + 1;
      if (j < len && html[j] == '#') {
        j++;
        uint32_t v = 0;
        if (j < len && (html[j] == 'x' || html[j] == 'X')) {
          j++;
          while (j < len && isxdigit((unsigned char)html[j])) {
            v = v * 16 +
                (isdigit((unsigned char)html[j]) ? html[j] - '0' : (tolower((unsigned char)html[j]) - 'a' + 10));
            j++;
          }
        } else {
          while (j < len && isdigit((unsigned char)html[j])) v = v * 10 + (html[j++] - '0');
        }
        if (j < len && html[j] == ';') {
          appendTextChar(b.chapterBuf, v ? v : 0xFFFD);
          i = j + 1;
        } else {
          b.chapterBuf += "&amp;";
          i++;
        }
        if (b.inHeading && b.pendingHeadingText.size() < 64) b.pendingHeadingText += '?';
        continue;
      }
      size_t nameLen = 0;
      while (j + nameLen < len && nameLen < 12 && isalnum((unsigned char)html[j + nameLen])) nameLen++;
      if (j + nameLen < len && html[j + nameLen] == ';' && nameLen > 0) {
        const int ecp = lookupEntity(html + j, nameLen);
        if (ecp >= 0) {
          appendTextChar(b.chapterBuf, (uint32_t)ecp);
          if (b.inHeading && b.pendingHeadingText.size() < 64 && ecp < 128 && ecp >= 32)
            b.pendingHeadingText += (char)ecp;
        } else {
          b.chapterBuf += "&amp;";
          b.chapterBuf.append(html + j, nameLen + 1);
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
      if (b.inHeading && b.pendingHeadingText.size() < 64 && uc >= 32) b.pendingHeadingText += c;
    } else if (mobi.isUtf8()) {
      // Valid sequences pass through untouched; continuation bytes are never '<' or '&'.
      const size_t n = validUtf8Length(reinterpret_cast<const uint8_t*>(html + i), len - i);
      if (n) {
        b.chapterBuf.append(html + i, n);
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

  if (!b.failed && (b.chapterHasContent() || b.chapterCount == 0)) b.flushChapter();
  if (b.failed) {
    LOG_ERR("MOBI", "conversion failed with %d", static_cast<int>(b.failure));
    return b.failure;
  }
  raw.reset();  // the book text is all written; the package below needs the room
  std::string().swap(b.chapterBuf);

  // 3) Manifest + spine + TOC. Built in buffers of exactly their size (TextBuilder.h): with
  // thousands of chapters each can pass a megabyte.
  // Cover metadata (EXTH 201): reference the cover image if the book has one
  // and it was extracted.
  const EpubBuilder::ImgInfo* cover = nullptr;
  if (mobi.coverRecindex() > 0 && mobi.coverRecindex() <= 0xFFFF) {
    cover = b.ensureImage((uint16_t)mobi.coverRecindex());
    if (b.failed) return b.failure;
  }
  const std::string titleXml = metadataToXml(mobi.title(), mobi.isUtf8());
  const std::string authorXml = metadataToXml(mobi.author(), mobi.isUtf8());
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
    for (const auto& im : b.images) {
      snprintf(line, sizeof(line), "<item id=\"img%05u\" href=\"", im.recindex);
      opf.add(line);
      opf.add(im.name);
      opf.add("\" media-type=\"");
      opf.add(im.media);
      opf.add("\"/>\n");
    }
    opf.add("</manifest>\n<spine toc=\"ncx\">\n");
    for (int c2 = 0; c2 < b.chapterCount; c2++) {
      snprintf(line, sizeof(line), "<itemref idref=\"ch%04d\"/>\n", c2);
      opf.add(line);
    }
    opf.add("</spine>\n</package>\n");
  };
  size_t opfLen = 0;
  auto opf = buildText(buildOpf, opfLen);
  if (!opf) {
    LOG_ERR("MOBI", "OOM: content.opf (%u bytes)", (unsigned)opfLen);
    return ConvertResult::NoMemory;
  }
  if (!b.zip.addFile("OEBPS/content.opf", (const uint8_t*)opf.get(), opfLen)) {
    LOG_ERR("MOBI", "EPUB write failed: content.opf");
    b.failZip();
    return b.failure;
  }
  opf.reset();
  if (!progress.report(97)) return ConvertResult::Cancelled;

  const auto buildNcx = [&](TextSink& ncx) {
    ncx.add(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n<head/>\n<docTitle><text>");
    ncx.add(titleXml);
    ncx.add("</text></docTitle>\n<navMap>\n");
    std::string escaped;  // one label: at most 64 bytes, five each once escaped
    for (int c2 = 0; c2 < b.chapterCount; c2++) {
      char line[96];
      snprintf(line, sizeof(line), "<navPoint id=\"n%04d\" playOrder=\"%d\"><navLabel><text>", c2, c2 + 1);
      ncx.add(line);
      const char* label = b.chapterTitle((size_t)c2);
      if (!*label) {
        snprintf(line, sizeof(line), "%d", c2 + 1);  // no words, so no language
        ncx.add(line);
      } else {
        escaped.clear();
        for (const char* ch = label; *ch; ch++) appendTextChar(escaped, (uint8_t)*ch);
        ncx.add(escaped);
      }
      snprintf(line, sizeof(line), "</text></navLabel><content src=\"chapter%04d.xhtml\"/></navPoint>\n", c2);
      ncx.add(line);
    }
    ncx.add("</navMap>\n</ncx>\n");
  };
  size_t ncxLen = 0;
  auto ncx = buildText(buildNcx, ncxLen);
  if (!ncx) {
    LOG_ERR("MOBI", "OOM: toc.ncx (%u bytes)", (unsigned)ncxLen);
    return ConvertResult::NoMemory;
  }
  if (!b.zip.addFile("OEBPS/toc.ncx", (const uint8_t*)ncx.get(), ncxLen) || !b.zip.finish()) {
    LOG_ERR("MOBI", "EPUB write failed: toc.ncx or central directory");
    b.failZip();
    return b.failure;
  }
  LOG_INF("MOBI", "converted: %d chapters, %u images", b.chapterCount, (unsigned)b.images.size());
  chapters = static_cast<uint32_t>(b.chapterCount);
  return ConvertResult::Ok;
}
