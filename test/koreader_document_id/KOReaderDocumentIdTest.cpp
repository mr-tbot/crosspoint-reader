#include <EarlierConversion.h>
#include <KOReaderDocumentId.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::string writeFile(const std::string& name, const std::string& bytes) {
  const auto dir = std::filesystem::temp_directory_path() / "koreader_document_id_test";
  std::filesystem::create_directories(dir);
  const std::string path = (dir / name).string();
  std::ofstream(path, std::ios::binary) << bytes;
  return path;
}

// Values from Python's hashlib: md5(b"abc"), md5(b"book.epub"), and md5 of
// "crosspoint-converted-epub:" followed by each.
constexpr char ABC_MD5[] = "900150983cd24fb0d6963f7d28e17f72";
constexpr char EPUB_NAME_MD5[] = "03053ffc045564439ff7f2cabb3b58c5";

TEST(KOReaderDocumentId, PlainFilesKeepKOReadersId) {
  EXPECT_EQ(KOReaderDocumentId::calculate(writeFile("book.epub", "abc")), ABC_MD5);
  EXPECT_EQ(KOReaderDocumentId::calculateFromFilename("/Books/book.epub"), EPUB_NAME_MD5);
}

TEST(KOReaderDocumentId, ConvertedBooksNeverShareTheNativeReadersId) {
  // The same bytes as a PDF or MOBI: positions are XPaths into the converted EPUB, so the id is
  // derived and differs from what KOReader computes when it opens the file natively.
  for (const char* name : {"book.pdf", "book.mobi", "book.AZW3", "book.prc"}) {
    const std::string id = KOReaderDocumentId::calculate(writeFile(name, "abc"));
    EXPECT_EQ(id, "aff2cd38ec2c932f2e3f76e30758bcb2") << name;
    EXPECT_NE(id, ABC_MD5) << name;
  }
  EXPECT_EQ(KOReaderDocumentId::calculateFromFilename("/Books/book.pdf"), "4755600268f0e34136d66c5fb09513cc");
  EXPECT_NE(KOReaderDocumentId::calculateFromFilename("/Books/book.pdf"),
            KOReaderDocumentId::calculateFromFilename("/Books/book.epub"));
  EXPECT_EQ(KOReaderDocumentId::calculate("/no/such/book.pdf"), "");
}

// The two books the earlier Murphy firmware converted on the owner's card. Both files are named
// book.epub; under the name they sync by, each has its own id (Python's hashlib: md5 of
// "mobi_a7c66239.epub" and of "pdf_69d22906.epub").
TEST(KOReaderDocumentId, EarlierConversionsDoNotShareBookEpubsId) {
  using bookconvert::earlier::syncName;
  const std::string bible = KOReaderDocumentId::calculateFromFilename(syncName("/.crosspoint/mobi_a7c66239/book.epub"));
  const std::string survival =
      KOReaderDocumentId::calculateFromFilename(syncName("/.crosspoint/pdf_69d22906/book.epub"));
  EXPECT_EQ(bible, "e3939aafe047bf61521f16468585909f");
  EXPECT_EQ(survival, "46cc9956b5cf78c67183c6ad651363a4");
  EXPECT_NE(bible, EPUB_NAME_MD5);
  EXPECT_NE(survival, EPUB_NAME_MD5);
}

}  // namespace
