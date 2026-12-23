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

TEST(FwUpdateFields, ImageFileNameIsDerived) {
  Entry e = sampleEntry();
  EXPECT_EQ(imageFileName(e), "crosspoint-t5s3-1798040000.bin");
  strcpy(e.board, "tdeck-pro");
  strcpy(e.app, "data-deck");
  e.build = 4294967295u;
  EXPECT_EQ(imageFileName(e), "data-deck-tdeck-pro-4294967295.bin");
}

TEST(FwUpdateFields, ContractCharacterSets) {
  // A2: board and app [a-z0-9-], version [A-Za-z0-9._+-]{1,64}.
  EXPECT_TRUE(isIdChar('a') && isIdChar('9') && isIdChar('-'));
  EXPECT_FALSE(isIdChar('_') || isIdChar('.') || isIdChar('A') || isIdChar('/'));
  EXPECT_TRUE(isValidVersion("2.1.0-dev-ota-auto-1a14d2d"));
  EXPECT_TRUE(isValidVersion("1.0+build_7"));
  EXPECT_FALSE(isValidVersion(""));
  EXPECT_FALSE(isValidVersion("2.1.0-dev-feat/x-abc"));
  EXPECT_FALSE(isValidVersion("2.1.0 x"));
  EXPECT_FALSE(isValidVersion("2.1.0|x"));
  EXPECT_TRUE(isValidVersion(std::string(64, 'v').c_str()));
  EXPECT_FALSE(isValidVersion(std::string(65, 'v').c_str()));
  static_assert(isValidVersion("2.1.0"), "usable in a static_assert");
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
  const std::string image = std::string("\xE9\x03\x02junk\0", 9) + "TBOTFW1|t5s3|crosspoint|2.1.0-dev+x|1798040000|" +
                            std::string("\0\xff\xff", 3);
  for (size_t split = 0; split <= image.size(); split++) {
    MarkerScanner s("t5s3", "crosspoint", 1798040000);
    feedString(s, image.substr(0, split));
    feedString(s, image.substr(split));
    ASSERT_EQ(s.count(), 1) << split;
    EXPECT_TRUE(markerMatches(s)) << split;
  }
  for (const auto& other : {MarkerScanner("t5s3", "crosspoint", 1798040001), MarkerScanner("tdeck-pro", "crosspoint"),
                            MarkerScanner("t5s3", "updater")}) {
    MarkerScanner s = other;
    feedString(s, image);
    EXPECT_EQ(s.count(), 1);
    EXPECT_FALSE(markerMatches(s));
  }
  MarkerScanner anyBuild("t5s3", "crosspoint");
  feedString(anyBuild, image);
  EXPECT_EQ(anyBuild.matching(), 1);
}

TEST(FwUpdateMarker, SkipsPartialAndMalformedOccurrences) {
  MarkerScanner s("tdeck-pro", "updater");
  // The magic alone, a format string, an uppercase board, a non-numeric
  // build, an empty field, a version character outside A2 and an overlapping
  // restart ("TBOT" + "TBOTFW1|").
  feedString(s, std::string("TBOTFW1|\0", 9));
  feedString(s, "TBOTFW1|%s|updater|");
  feedString(s, "TBOTFW1|T5S3|crosspoint|1|2|");
  feedString(s, "TBOTFW1|t5s3|crosspoint|1|12a|");
  feedString(s, "TBOTFW1||crosspoint|1|2|");
  feedString(s, "TBOTFW1|t5s3|crosspoint|1 2|3|");
  feedString(s, "TBOTFW1|t5s3|crosspoint|1|4294967296|");
  feedString(s, "TBOTTBOTFW1|tdeck-pro|updater|0.1.0|1798000000|");
  EXPECT_EQ(s.count(), 1);
  EXPECT_EQ(s.matching(), 1);
}

TEST(FwUpdateMarker, FindsAMarkerThatStartsInsideAFailedOne) {
  // Review finding 4: the second magic begins inside the first candidate's
  // version field, which then fails on its build.
  MarkerScanner a("t5s3", "crosspoint", 5);
  feedString(a, "TBOTFW1|a|b|TBOTFW1|t5s3|crosspoint|v|5|");
  EXPECT_EQ(a.count(), 1);
  EXPECT_TRUE(markerMatches(a));

  MarkerScanner b("t5s3", "crosspoint");
  feedString(b, "TBOTFW1|t5s3|crosspoint|v|5|TBOTFW1|x|y|TBOTFW1|t5s3|crosspoint|w|9|");
  EXPECT_EQ(b.count(), 2);
  EXPECT_EQ(b.matching(), 2);

  // The first candidate's version runs past 64 characters in the middle of
  // the second magic.
  MarkerScanner c("tdeck-pro", "updater");
  feedString(c, "TBOTFW1|t5s3|crosspoint|" + std::string(60, 'v') + "TBOTFW1|tdeck-pro|updater|1|7|");
  EXPECT_EQ(c.count(), 1);
  EXPECT_EQ(c.matching(), 1);

  // Both complete: a valid marker whose version is "TBOTFW1".
  MarkerScanner d("t5s3", "crosspoint");
  feedString(d, "TBOTFW1|t5s3|crosspoint|TBOTFW1|5|crosspoint|v|6|");
  EXPECT_EQ(d.count(), 2);
  EXPECT_EQ(d.matching(), 1);
}

// A version longer than the id fields must not disturb the scanner's own state: the counts after
// it are the proof (a stray write lands on the second candidate and the counters).
TEST(FwUpdateMarker, LongVersionsLeaveTheCountsRight) {
  const std::string v60(60, 'v');
  const std::string v41(41, 'v');
  MarkerScanner a("t5s3", "crosspoint");
  feedString(a, "TBOTFW1|t5s3|crosspoint|1.0|5|TBOTFW1|x|y|v|7|TBOTFW1|a|b|TBOTFW1|c|d|" + v60 + "|1|");
  EXPECT_EQ(a.count(), 3);
  EXPECT_EQ(a.matching(), 1);
  MarkerScanner b("t5s3", "crosspoint", 9);
  feedString(b, "TBOTFW1|t5s3|crosspoint|" + v41 + "|9|");
  EXPECT_EQ(b.count(), 1);
  EXPECT_EQ(b.matching(), 1);
}

TEST(FwUpdateMarker, TwoMarkersDoNotMatch) {
  MarkerScanner s("t5s3", "crosspoint", 5);
  feedString(s, "TBOTFW1|t5s3|crosspoint|a|5|xxTBOTFW1|t5s3|crosspoint|b|6|");
  EXPECT_EQ(s.count(), 2);
  EXPECT_EQ(s.matching(), 1);
  EXPECT_FALSE(markerMatches(s));
}

TEST(FwUpdateMarker, OverlongFieldsAreRejected) {
  MarkerScanner s("t5s3", "crosspoint");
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

  // A5: "retry" decides whether a failed build is tried again; missing = retry.
  EXPECT_TRUE(r.retry);
  const std::string final = R"({"ok":false,"build":1798040000,"error":"sig","retry":false})";
  ASSERT_TRUE(parseUpdaterResult(final.data(), final.size(), r));
  EXPECT_FALSE(r.retry);
  const std::string again = R"({"ok":false,"build":1798040000,"error":"io","retry":true})";
  ASSERT_TRUE(parseUpdaterResult(again.data(), again.size(), r));
  EXPECT_TRUE(r.retry);

  for (const char* bad : {R"({"ok":true})", R"({"build":5})", R"({"ok":true,"build":"5"})", R"({"ok":true,"build":5)",
                          "garbage", R"({"ok":true,"build":5}{})"}) {
    EXPECT_FALSE(parseUpdaterResult(bad, strlen(bad), r)) << bad;
  }
}

TEST(FwUpdateResult, WhatIsRememberedAsFailed) {
  const uint64_t own = 100, handed = 200;
  UpdaterResult r;
  r.ok = true;
  r.build = own;
  EXPECT_EQ(failedForGood(r, own, 0), 0u);
  // Review finding 6: success for another build is remembered (the handed one).
  r.build = 300;
  EXPECT_EQ(failedForGood(r, own, handed), handed);
  EXPECT_EQ(failedForGood(r, own, 0), 300u);
  r.build = handed;
  EXPECT_EQ(failedForGood(r, own, handed), handed);
  // A5: a failure is remembered only when the updater says not to retry.
  r.ok = false;
  r.retry = true;
  EXPECT_EQ(failedForGood(r, own, handed), 0u);
  r.retry = false;
  EXPECT_EQ(failedForGood(r, own, handed), handed);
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

TEST(FwManifest, RefusesAFileNameOtherThanTheDerivedOne) {
  // A1 and review findings 1 and 2: `file` is not signed, so only the name
  // derived from the signed fields is accepted. A value longer than the JSON
  // token buffer never reaches a callback and must not pass as "".
  for (const std::string& file : {std::string("job.json"), std::string("result.json"),
                                  std::string("crosspoint-t5s3-1798040000.bin.part"),
                                  std::string("crosspoint-t5s3-1798040001.bin"), std::string("x.bin"),
                                  std::string(2100, 'a'), std::string(81, 'a')}) {
    std::string entry = entryJson("t5s3", "crosspoint");
    entry.replace(entry.find("crosspoint-t5s3-1798040000.bin"), strlen("crosspoint-t5s3-1798040000.bin"), file);
    Entry e;
    EXPECT_EQ(parse(manifest(entry), e), FwManifestParser::Result::Malformed) << file.substr(0, 40);
  }
}

TEST(FwManifest, RefusesOverlongValuesTheTokenBufferDrops) {
  const std::string longDigits(2100, '1');
  const std::string longText(2100, 'v');
  const struct {
    const char* from;
    std::string to;
  } edits[] = {
      {"1798040000,", longDigits + ","},
      {"5403024", longDigits},
      {"2.1.0-dev-ota-auto-abc1234", longText},
      {SHA, longText},
      {SIG, longText},
  };
  for (const auto& edit : edits) {
    std::string entry = entryJson("t5s3", "crosspoint");
    entry.replace(entry.find(edit.from), strlen(edit.from), edit.to);
    Entry e;
    EXPECT_EQ(parse(manifest(entry), e), FwManifestParser::Result::Malformed) << edit.from;
  }
}

TEST(FwManifest, FieldLimitsOfA2) {
  // The largest build is accepted, one more is not.
  std::string entry = entryJson("t5s3", "crosspoint");
  for (const char* build : {"4294967295", "4294967296"}) {
    std::string edited = entry;
    edited.replace(edited.find("1798040000,"), 10, build);
    edited.replace(edited.find("1798040000.bin"), 10, build);
    Entry e;
    EXPECT_EQ(parse(manifest(edited), e), std::string(build) == "4294967295" ? FwManifestParser::Result::Found
                                                                             : FwManifestParser::Result::Malformed)
        << build;
  }
  for (const char* version : {"2.1.0 x", "2.1.0-feat/x", "2.1.0!", "v\u00e9"}) {
    std::string edited = entry;
    edited.replace(edited.find("2.1.0-dev-ota-auto-abc1234"), strlen("2.1.0-dev-ota-auto-abc1234"), version);
    Entry e;
    EXPECT_EQ(parse(manifest(edited), e), FwManifestParser::Result::Malformed) << version;
  }
}

TEST(FwUpdateDownload, NeverMoreThanTheSignedSize) {
  // Review finding 3 and A4: a chunk that would pass the signed size stops the download.
  EXPECT_TRUE(downloadMayContinue(0, 4096, 5403024, true, true));
  EXPECT_TRUE(downloadMayContinue(5403024 - 4096, 4096, 5403024, true, true));
  EXPECT_FALSE(downloadMayContinue(5403024 - 4096, 4097, 5403024, true, true));
  EXPECT_FALSE(downloadMayContinue(5403024, 1, 5403024, false, false));
  EXPECT_FALSE(downloadMayContinue(5403025, 0, 5403024, false, false));
  // A6: an automatic run stops once the setting is off; Check now does not.
  EXPECT_FALSE(downloadMayContinue(0, 1, 5403024, true, false));
  EXPECT_TRUE(downloadMayContinue(0, 1, 5403024, false, false));
}

TEST(FwUpdateSchedule, RetryAfterTenMinutesAtMostThreeTimes) {
  // A4: a 429 or a cut download is due again after 10 minutes, 3 times, then
  // only at the next 6-hour check.
  const int64_t t = 1798040000;
  uint8_t retries = 0;
  for (int i = 1; i <= 3; i++) {
    const int64_t last = recordCheck(t, true, retries);
    EXPECT_EQ(retries, i);
    EXPECT_FALSE(autoCheckDue(t + RETRY_SECONDS - 1, last));
    EXPECT_TRUE(autoCheckDue(t + RETRY_SECONDS, last));
  }
  EXPECT_EQ(recordCheck(t, true, retries), t);
  EXPECT_EQ(retries, 0);
  retries = 2;
  EXPECT_EQ(recordCheck(t, false, retries), t);
  EXPECT_EQ(retries, 0);
  EXPECT_EQ(recordCheck(0, true, retries), 1);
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
