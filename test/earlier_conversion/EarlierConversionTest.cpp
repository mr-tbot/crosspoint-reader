#include "EarlierConversion.h"

#include <gtest/gtest.h>

using namespace bookconvert::earlier;

namespace {
// Measured on the owner's card: the folders the earlier firmware made, and the EPUB cache
// folders (std::to_string of the same hash of the book.epub path) that hold the places.
// The device's std::hash is 32-bit; this 64-bit host's is not, so only these values prove it.
constexpr char BIBLE[] = "/eBooks/Holy Bible - The Illustrated Ki - MobileReference.mobi";
constexpr char SURVIVAL[] = "/eBooks/Essential Survival Skills - Colin Towell.pdf";

struct Tag {
  uint32_t v[4];
};
}  // namespace

TEST(EarlierConversion, FoldersOnTheOwnersCard) {
  EXPECT_EQ(pathHash(BIBLE), 0xa7c66239u);
  EXPECT_EQ(pathHash(SURVIVAL), 0x69d22906u);
  EXPECT_EQ(folder(BIBLE, false), "/.crosspoint/mobi_a7c66239");
  EXPECT_EQ(folder(SURVIVAL, true), "/.crosspoint/pdf_69d22906");
}

TEST(EarlierConversion, FolderHashKeepsItsLeadingZero) {
  EXPECT_EQ(pathHash("/eBooks/Book 35.mobi"), 0x0d5c4ea0u);
  EXPECT_EQ(folder("/eBooks/Book 35.mobi", false), "/.crosspoint/mobi_0d5c4ea0");
}

TEST(EarlierConversion, SyncNameIsTheFolderNotBookEpub) {
  EXPECT_EQ(syncName("/.crosspoint/mobi_a7c66239/book.epub"), "/.crosspoint/mobi_a7c66239.epub");
  EXPECT_EQ(syncName("/.crosspoint/pdf_69d22906/book.epub"), "/.crosspoint/pdf_69d22906.epub");
  // Anything else keeps its own name: an ordinary book.epub, this firmware's conversions,
  // other files or deeper folders of an earlier conversion.
  for (const char* other : {"/eBooks/book.epub", "/.crosspoint/book.epub", "/book.epub", "",
                            "/.crosspoint/epub_2555190220_350594_1545666560/converted.epub",
                            "/.crosspoint/epub_3411130177/book.epub", "/.crosspoint/mobi_a7c66239/src.bin",
                            "/.crosspoint/mobi_a7c6623/book.epub", "/.crosspoint/mobi_a7c66239/x/book.epub",
                            "/x/.crosspoint/mobi_a7c66239/book.epub"}) {
    EXPECT_EQ(syncName(other), "") << other;
  }
}

TEST(EarlierConversion, PlaceFoldersOnTheOwnersCard) {
  EXPECT_EQ(pathHash("/.crosspoint/mobi_a7c66239/book.epub"), 3411130177u);
  EXPECT_EQ(pathHash("/.crosspoint/pdf_69d22906/book.epub"), 4167441115u);
}

TEST(EarlierConversion, TailBytesAndEmptyPath) {
  // Every tail length (0-3 bytes after the last word) goes through its own branch.
  EXPECT_NE(pathHash("a"), pathHash("b"));
  EXPECT_NE(pathHash("abcde"), pathHash("abcdf"));
  EXPECT_NE(pathHash("abcdef"), pathHash("abcdeg"));
  EXPECT_NE(pathHash("abcdefg"), pathHash("abcdefh"));
  EXPECT_NE(pathHash(""), pathHash("a"));
}

TEST(EarlierConversion, MobiTag) {
  const Tag t{{4, 123456, 0xdeadbeef, 0}};
  const auto* p = reinterpret_cast<const uint8_t*>(t.v);
  EXPECT_TRUE(tagMatches(p, 12, false, 999, 0xdeadbeef));  // text length is not the file size
  EXPECT_FALSE(tagMatches(p, 12, false, 999, 0xdeadbeee));  // another source
  EXPECT_FALSE(tagMatches(p, 16, false, 999, 0xdeadbeef));  // not a MOBI tag
  EXPECT_FALSE(tagMatches(p, 11, false, 999, 0xdeadbeef));  // cut short
  const Tag old{{3, 123456, 0xdeadbeef, 0}};
  EXPECT_FALSE(tagMatches(reinterpret_cast<const uint8_t*>(old.v), 12, false, 999, 0xdeadbeef));
}

TEST(EarlierConversion, PdfTag) {
  const Tag t{{2, 5000, 0x01020304, 77}};
  const auto* p = reinterpret_cast<const uint8_t*>(t.v);
  EXPECT_TRUE(tagMatches(p, 16, true, 5000, 0x01020304));
  EXPECT_FALSE(tagMatches(p, 16, true, 5001, 0x01020304));  // size changed
  EXPECT_FALSE(tagMatches(p, 16, true, 5000, 0x01020305));  // content changed
  EXPECT_FALSE(tagMatches(p, 12, true, 5000, 0x01020304));
  EXPECT_FALSE(tagMatches(p, 17, true, 5000, 0x01020304));
  const Tag mobi{{4, 5000, 0x01020304, 77}};
  EXPECT_FALSE(tagMatches(reinterpret_cast<const uint8_t*>(mobi.v), 16, true, 5000, 0x01020304));
}

TEST(EarlierConversion, OpensOnlyAMatchingZip) {
  const uint8_t zip[] = {'P', 'K', 3, 4};
  const uint8_t empty[] = {0, 0, 0, 0};
  EXPECT_TRUE(useEarlier(true, zip, 4));
  EXPECT_FALSE(useEarlier(false, zip, 4));   // foreign or missing src.bin: convert
  EXPECT_FALSE(useEarlier(true, empty, 4));  // not an EPUB
  EXPECT_FALSE(useEarlier(true, zip, 3));    // unreadable or cut short
  EXPECT_FALSE(useEarlier(true, zip, 0));
}
