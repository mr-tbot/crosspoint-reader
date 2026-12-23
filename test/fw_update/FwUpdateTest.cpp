#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "lib/FwUpdate/FwUpdate.h"
#include "lib/JsonParser/FwManifestParser.h"

using namespace fwupdate;

namespace {

const char* const SHA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
const char* const SIG =
    "MEUCIQDlHdIamahj7ClGT3y9s2Fbby07386Lyaam19sjPvKCmAIgUI47+7YpcX0nOqCshep/3zj9zWqFCobCYp00reLQ5fY=";

Entry sampleEntry() {
  Entry e;
  strcpy(e.board, "t5s3");
  strcpy(e.app, "crosspoint");
  strcpy(e.version, "2.1.0-dev-ota-auto-abc1234");
  e.build = 1798040000;
  e.size = 5403024;
  strcpy(e.sha256, SHA);
  strcpy(e.file, "crosspoint-t5s3-1798040000.bin");
  strcpy(e.sig, SIG);
  return e;
}

std::string entryJson(const char* board, const char* app, const std::string& extra = "") {
  return std::string("{\"board\":\"") + board + "\",\"app\":\"" + app +
         "\",\"version\":\"2.1.0-dev-ota-auto-abc1234\",\"build\":1798040000,\"size\":5403024,\"sha256\":\"" + SHA +
         "\",\"file\":\"crosspoint-t5s3-1798040000.bin\",\"sig\":\"" + SIG + "\"" + extra + "}";
}

FwManifestParser::Result parse(const std::string& json, Entry& out, bool byteByByte = false) {
  FwManifestParser parser("t5s3", "crosspoint");
  if (byteByByte) {
    for (char c : json) parser.feed(&c, 1);
  } else {
    parser.feed(json.data(), json.size());
  }
  return parser.finish(out);
}

std::string manifest(const std::string& entries) { return "{\"v\":1,\"entries\":[" + entries + "]}"; }

void feedString(MarkerScanner& s, const std::string& bytes) {
  s.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

}  // namespace

TEST(FwUpdateFields, ParseDecimal) {
  uint64_t v = 0;
  EXPECT_TRUE(parseDecimal("1798040000", 10, 0xFFFFFFFFFFFFULL, v));
  EXPECT_EQ(v, 1798040000u);
  EXPECT_FALSE(parseDecimal("", 0, 100, v));
  EXPECT_FALSE(parseDecimal("01", 2, 100, v));
  EXPECT_FALSE(parseDecimal("-1", 2, 100, v));
  EXPECT_FALSE(parseDecimal("1e3", 3, 10000, v));
  EXPECT_FALSE(parseDecimal("101", 3, 100, v));
  EXPECT_TRUE(parseDecimal("0", 1, 100, v));
}

TEST(FwUpdateFields, FileNames) {
  EXPECT_TRUE(isValidFileName("data-deck-tdeck-pro-1798040000.bin", 34));
  EXPECT_FALSE(isValidFileName("..", 2));
  EXPECT_FALSE(isValidFileName(".hidden.bin", 11));
  EXPECT_FALSE(isValidFileName("a/b.bin", 7));
  EXPECT_FALSE(isValidFileName("A.bin", 5));
  EXPECT_FALSE(isValidFileName("", 0));
  const std::string longName(81, 'a');
  EXPECT_FALSE(isValidFileName(longName.c_str(), longName.size()));
}

TEST(FwUpdateFields, Sha256Hex) {
  EXPECT_TRUE(isValidSha256Hex(SHA, 64));
  std::string upper(SHA);
  upper[10] = 'A';
  EXPECT_FALSE(isValidSha256Hex(upper.c_str(), 64));
  EXPECT_FALSE(isValidSha256Hex(SHA, 63));
}

TEST(FwUpdateSignedMessage, MatchesTheContractBytes) {
  EXPECT_EQ(signedMessage(sampleEntry()),
            std::string("TBOTFW1\nt5s3\ncrosspoint\n2.1.0-dev-ota-auto-abc1234\n1798040000\n5403024\n") + SHA + "\n");
}

TEST(FwUpdateDecide, AllVerdicts) {
  const Entry e = sampleEntry();
  EXPECT_EQ(decide(e, true, 1798039999, 0, 0x530000), Verdict::Install);
  EXPECT_EQ(decide(e, false, 1798039999, 0, 0x530000), Verdict::BadSignature);
  EXPECT_EQ(decide(e, true, 1798040000, 0, 0x530000), Verdict::NotNewer);
  EXPECT_EQ(decide(e, true, 1798040001, 0, 0x530000), Verdict::NotNewer);
  EXPECT_EQ(decide(e, true, 1, 1798040000, 0x530000), Verdict::FailedBefore);
  EXPECT_EQ(decide(e, true, 1, 0, 5403023), Verdict::TooLarge);
  EXPECT_EQ(decide(e, true, 1, 0, 5403024), Verdict::Install);
  // A bad signature wins over everything else.
  EXPECT_EQ(decide(e, false, 1798040000, 1798040000, 1), Verdict::BadSignature);
}

TEST(FwUpdateSchedule, SixHours) {
  const int64_t t = 1798040000;
  EXPECT_TRUE(autoCheckDue(t, 0));
  EXPECT_TRUE(autoCheckDue(0, 0));
  EXPECT_FALSE(autoCheckDue(0, t));
  EXPECT_FALSE(autoCheckDue(0, 1));
  EXPECT_FALSE(autoCheckDue(t + CHECK_INTERVAL_SECONDS - 1, t));
  EXPECT_TRUE(autoCheckDue(t + CHECK_INTERVAL_SECONDS, t));
  EXPECT_TRUE(autoCheckDue(t, 1));        // checked once without a clock
  EXPECT_TRUE(autoCheckDue(t, t + 100));  // clock went backwards
}

TEST(FwUpdateSchedule, Power) {
  EXPECT_TRUE(powerAllowsInstall(true, 30, false));
  EXPECT_FALSE(powerAllowsInstall(true, 29, false));
  EXPECT_FALSE(powerAllowsInstall(false, 100, false));
  EXPECT_TRUE(powerAllowsInstall(false, 0, true));
  EXPECT_TRUE(powerAllowsInstall(true, 5, true));
}

TEST(FwUpdateMarker, FindsOneMarkerInAnyChunking) {
  const std::string image = std::string("\xE9\x03\x02junk\0", 9) + "TBOTFW1|t5s3|crosspoint|2.1.0-dev x|1798040000|" +
                            std::string("\0\xff\xff", 3);
  for (size_t split = 0; split <= image.size(); split++) {
    MarkerScanner s;
    feedString(s, image.substr(0, split));
    feedString(s, image.substr(split));
    ASSERT_EQ(s.count(), 1) << split;
    EXPECT_STREQ(s.first().board, "t5s3");
    EXPECT_STREQ(s.first().app, "crosspoint");
    EXPECT_STREQ(s.first().version, "2.1.0-dev x");
    EXPECT_EQ(s.first().build, 1798040000u);
    EXPECT_TRUE(markerMatches(s, "t5s3", "crosspoint", 1798040000));
    EXPECT_FALSE(markerMatches(s, "t5s3", "crosspoint", 1798040001));
    EXPECT_FALSE(markerMatches(s, "tdeck-pro", "crosspoint", 1798040000));
    EXPECT_FALSE(markerMatches(s, "t5s3", "updater", 1798040000));
  }
}

TEST(FwUpdateMarker, SkipsPartialAndMalformedOccurrences) {
  MarkerScanner s;
  // The scanner's own magic literal, a format string, an uppercase board, a
  // non-numeric build and an overlapping restart ("TBOT" + "TBOTFW1|").
  feedString(s, std::string("TBOTFW1|\0", 9));
  feedString(s, "TBOTFW1|%s|updater|");
  feedString(s, "TBOTFW1|T5S3|crosspoint|1|2|");
  feedString(s, "TBOTFW1|t5s3|crosspoint|1|12a|");
  feedString(s, "TBOTFW1||crosspoint|1|2|");
  feedString(s, "TBOTTBOTFW1|tdeck-pro|updater|0.1.0|1798000000|");
  ASSERT_EQ(s.count(), 1);
  EXPECT_STREQ(s.first().board, "tdeck-pro");
  EXPECT_STREQ(s.first().app, "updater");
  EXPECT_EQ(s.first().build, 1798000000u);
}

TEST(FwUpdateMarker, TwoMarkersDoNotMatch) {
  MarkerScanner s;
  feedString(s, "TBOTFW1|t5s3|crosspoint|a|5|xxTBOTFW1|t5s3|crosspoint|b|6|");
  EXPECT_EQ(s.count(), 2);
  EXPECT_FALSE(markerMatches(s, "t5s3", "crosspoint", 5));
}

TEST(FwUpdateMarker, OverlongFieldsAreRejected) {
  MarkerScanner s;
  feedString(s, "TBOTFW1|" + std::string(33, 'a') + "|crosspoint|v|1|");
  feedString(s, "TBOTFW1|t5s3|crosspoint|" + std::string(65, 'v') + "|1|");
  EXPECT_EQ(s.count(), 0);
}

TEST(FwUpdateJob, ContractShape) {
  Entry e = sampleEntry();
  strcpy(e.version, "2.1.0 \"q\" \\x");
  EXPECT_EQ(jobJson(e, "crossp", "/update/crosspoint-t5s3-1798040000.bin"),
            std::string("{\"v\":1,\"target\":\"crossp\",\"file\":\"/update/crosspoint-t5s3-1798040000.bin\","
                        "\"board\":\"t5s3\",\"app\":\"crosspoint\",\"version\":\"2.1.0 \\\"q\\\" \\\\x\","
                        "\"build\":1798040000,\"size\":5403024,\"sha256\":\"") +
                SHA + "\",\"sig\":\"" + SIG + "\"}\n");
}

TEST(FwUpdateResult, Parses) {
  UpdaterResult r;
  const std::string ok = R"({"ok":true,"build":1798040000})";
  ASSERT_TRUE(parseUpdaterResult(ok.data(), ok.size(), r));
  EXPECT_TRUE(r.ok);
  EXPECT_EQ(r.build, 1798040000u);

  const std::string failed = R"({"ok":false,"build":1798040000,"error":"sha256"})";
  ASSERT_TRUE(parseUpdaterResult(failed.data(), failed.size(), r));
  EXPECT_FALSE(r.ok);
  EXPECT_STREQ(r.error, "sha256");

  for (const char* bad : {R"({"ok":true})", R"({"build":5})", R"({"ok":true,"build":"5"})", R"({"ok":true,"build":5)",
                          "garbage", R"({"ok":true,"build":5}{})"}) {
    EXPECT_FALSE(parseUpdaterResult(bad, strlen(bad), r)) << bad;
  }
}

TEST(FwManifest, FindsOurEntry) {
  const std::string json = manifest(entryJson("tdeck-pro", "data-deck") + "," + entryJson("t5s3", "crosspoint") + "," +
                                    entryJson("t5s3", "updater"));
  for (const bool byteByByte : {false, true}) {
    Entry e;
    ASSERT_EQ(parse(json, e, byteByByte), FwManifestParser::Result::Found);
    EXPECT_STREQ(e.board, "t5s3");
    EXPECT_STREQ(e.app, "crosspoint");
    EXPECT_STREQ(e.version, "2.1.0-dev-ota-auto-abc1234");
    EXPECT_EQ(e.build, 1798040000u);
    EXPECT_EQ(e.size, 5403024u);
    EXPECT_STREQ(e.sha256, SHA);
    EXPECT_STREQ(e.file, "crosspoint-t5s3-1798040000.bin");
    EXPECT_STREQ(e.sig, SIG);
  }
}

TEST(FwManifest, IgnoresUnknownKeysAndOtherEntries) {
  const std::string other = R"({"board":"BAD BOARD","app":5,"file":"../x","nested":{"a":[1,2]}})";
  const std::string json = R"({"v":1,"note":{"x":[{"board":"t5s3"}]},"entries":[)" + other + "," +
                           entryJson("t5s3", "crosspoint", R"(,"extra":{"k":[true,null]})") + "]}";
  Entry e;
  EXPECT_EQ(parse(json, e), FwManifestParser::Result::Found);
}

TEST(FwManifest, NoEntry) {
  Entry e;
  EXPECT_EQ(parse(manifest(entryJson("murphy-m3", "crosspoint")), e), FwManifestParser::Result::NoEntry);
  EXPECT_EQ(parse(manifest(""), e), FwManifestParser::Result::NoEntry);
}

TEST(FwManifest, RejectsBadManifests) {
  Entry e;
  const std::string ours = entryJson("t5s3", "crosspoint");
  for (const std::string& bad : {
           std::string("{\"entries\":[") + ours + "]}",
           std::string("{\"v\":2,\"entries\":[") + ours + "]}",
           std::string("{\"v\":\"1\",\"entries\":[") + ours + "]}",
           manifest(ours + "," + ours),
           manifest(ours).substr(0, manifest(ours).size() - 1),
           std::string("[") + manifest(ours) + "]",
           manifest(ours) + "{}",
       }) {
    EXPECT_EQ(parse(bad, e), FwManifestParser::Result::Malformed) << bad;
  }
}

TEST(FwManifest, RejectsABadFieldInOurEntry) {
  const std::string shaUpper = std::string(SHA).replace(0, 1, "A");
  const struct {
    const char* from;
    std::string to;
  } edits[] = {
      {"\"build\":1798040000", "\"build\":\"1798040000\""},
      {"\"build\":1798040000", "\"build\":0"},
      {"\"build\":1798040000", "\"build\":-5"},
      {"\"size\":5403024", "\"size\":0"},
      {"\"size\":5403024", "\"size\":1.5"},
      {SHA, shaUpper},
      {"crosspoint-t5s3-1798040000.bin", "../crosspoint.bin"},
      {"crosspoint-t5s3-1798040000.bin", ".."},
      {"2.1.0-dev-ota-auto-abc1234", "2.1.0|x"},
      {"2.1.0-dev-ota-auto-abc1234", ""},
      {SIG, "not base64!"},
      {",\"sig\":", ",\"sig\":\"x\",\"sig\":"},
      {"\"file\":", "\"file\":{\"a\":1},\"filex\":"},
  };
  for (const auto& edit : edits) {
    std::string entry = entryJson("t5s3", "crosspoint");
    const size_t at = entry.find(edit.from);
    ASSERT_NE(at, std::string::npos) << edit.from;
    entry.replace(at, strlen(edit.from), edit.to);
    Entry e;
    EXPECT_EQ(parse(manifest(entry), e), FwManifestParser::Result::Malformed) << entry;
  }
  // A missing field.
  std::string entry = entryJson("t5s3", "crosspoint");
  entry.replace(entry.find(",\"sig\""), std::string(",\"sig\":\"").size() + strlen(SIG) + 1, "");
  Entry e;
  EXPECT_EQ(parse(manifest(entry), e), FwManifestParser::Result::Malformed) << entry;
}
