#include <gtest/gtest.h>
// clang-format off
#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/settings.h>
// clang-format on
#include <wolfssl/wolfcrypt/coding.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

#include "lib/FwUpdate/FwSignature.h"

using namespace fwupdate;

namespace {

// A throwaway key and signature made with the OpenSSL command line
// (openssl dgst -sha256 -sign) over signedMessage(sampleEntry()).
const uint8_t OPENSSL_KEY[PUBLIC_KEY_SIZE] = {
    0x04, 0x93, 0x49, 0xd2, 0x0f, 0xf4, 0x9f, 0x1d, 0x3f, 0xd3, 0x13, 0x22, 0x4c, 0xac, 0x6d, 0x64, 0xfc,
    0x34, 0xcf, 0xf2, 0xa3, 0x31, 0x83, 0xd1, 0xc5, 0x5b, 0xba, 0x46, 0x52, 0x23, 0xa5, 0xce, 0x9c, 0xdf,
    0x4f, 0x35, 0x2a, 0xb7, 0x1a, 0x0c, 0x73, 0x61, 0x81, 0xe8, 0xcb, 0xf0, 0x2a, 0x61, 0xe6, 0x27, 0xa0,
    0xa0, 0xc8, 0x3a, 0xff, 0x58, 0xfc, 0x69, 0x50, 0x57, 0x34, 0x38, 0x8a, 0xa5, 0x3f};
const char* const OPENSSL_SIG =
    "MEUCIQDlHdIamahj7ClGT3y9s2Fbby07386Lyaam19sjPvKCmAIgUI47+7YpcX0nOqCshep/3zj9zWqFCobCYp00reLQ5fY=";

Entry sampleEntry() {
  Entry e;
  strcpy(e.board, "t5s3");
  strcpy(e.app, "crosspoint");
  strcpy(e.version, "2.1.0-dev-ota-auto-abc1234");
  e.build = 1798040000;
  e.size = 5403024;
  strcpy(e.sha256, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  strcpy(e.file, "crosspoint-t5s3-1798040000.bin");
  strcpy(e.sig, OPENSSL_SIG);
  return e;
}

// Signs `e` with a fresh key made by wolfCrypt; returns the public key.
void signWithFreshKey(Entry& e, uint8_t (&publicKey)[PUBLIC_KEY_SIZE]) {
  WC_RNG rng;
  ecc_key key;
  ASSERT_EQ(wc_InitRng(&rng), 0);
  ASSERT_EQ(wc_ecc_init(&key), 0);
  ASSERT_EQ(wc_ecc_make_key_ex(&rng, 32, &key, ECC_SECP256R1), 0);
  word32 pubLen = PUBLIC_KEY_SIZE;
  ASSERT_EQ(wc_ecc_export_x963(&key, publicKey, &pubLen), 0);
  const std::string msg = signedMessage(e);
  byte hash[WC_SHA256_DIGEST_SIZE];
  ASSERT_EQ(wc_Sha256Hash(reinterpret_cast<const byte*>(msg.data()), msg.size(), hash), 0);
  byte der[80];
  word32 derLen = sizeof(der);
  ASSERT_EQ(wc_ecc_sign_hash(hash, sizeof(hash), der, &derLen, &rng, &key), 0);
  byte b64[MAX_SIG_B64 + 8];
  word32 b64Len = sizeof(b64);
  ASSERT_EQ(Base64_Encode_NoNl(der, derLen, b64, &b64Len), 0);
  ASSERT_LE(b64Len, MAX_SIG_B64);
  memcpy(e.sig, b64, b64Len);
  e.sig[b64Len] = '\0';
  wc_ecc_free(&key);
  wc_FreeRng(&rng);
}

}  // namespace

TEST(FwSignature, VerifiesAnOpenSslSignature) { EXPECT_TRUE(verifyEntrySignature(sampleEntry(), OPENSSL_KEY)); }

TEST(FwSignature, EverySignedFieldIsCovered) {
  const Entry good = sampleEntry();
  Entry e = good;
  e.build++;
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = good;
  e.size--;
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = good;
  e.sha256[63] = 'e';
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = good;
  strcpy(e.board, "tdeck-pro");
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = good;
  strcpy(e.app, "data-deck");
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = good;
  strcpy(e.version, "2.1.0-dev-ota-auto-abc1235");
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  // The file name is not signed; the size and SHA-256 are.
  e = good;
  strcpy(e.file, "other.bin");
  EXPECT_TRUE(verifyEntrySignature(e, OPENSSL_KEY));
}

TEST(FwSignature, RejectsBrokenSignatures) {
  Entry e = sampleEntry();
  e.sig[0] = '\0';
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = sampleEntry();
  strcpy(e.sig, "!!!!");
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  e = sampleEntry();
  e.sig[20] = e.sig[20] == 'A' ? 'B' : 'A';
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
}

TEST(FwSignature, FreshWolfCryptKey) {
  Entry e = sampleEntry();
  uint8_t publicKey[PUBLIC_KEY_SIZE];
  signWithFreshKey(e, publicKey);
  EXPECT_TRUE(verifyEntrySignature(e, publicKey));
  EXPECT_FALSE(verifyEntrySignature(e, OPENSSL_KEY));
  EXPECT_FALSE(verifyEntrySignature(e, RELEASE_PUBLIC_KEY));
}

TEST(FwSignature, ReleaseKeyIsAValidP256Point) {
  ecc_key key;
  ASSERT_EQ(wc_ecc_init(&key), 0);
  EXPECT_EQ(wc_ecc_import_x963_ex(RELEASE_PUBLIC_KEY, PUBLIC_KEY_SIZE, &key, ECC_SECP256R1), 0);
  EXPECT_EQ(wc_ecc_check_key(&key), 0);
  wc_ecc_free(&key);
  EXPECT_FALSE(verifyEntrySignature(sampleEntry(), RELEASE_PUBLIC_KEY));
}

TEST(FwSignature, ReleaseKeyMatchesTheContractKeyFile) {
  // fw-signing-p256.pub.hex of the contract, and the file itself when present.
  std::string expected = "04d629c019a656ab30e7c7afe990d38b0604fddb1e34fe2d0e4558be8545588a90"
                         "3f416c2aaa86c30bb44382fd8eafe97d31e111ad7ec1d13ab78b027cd74b7ea3";
  if (FILE* f = fopen("/scratch/mr_tbot/tmp/ota-design/fw-signing-p256.pub.hex", "r")) {
    char line[160] = "";
    if (fgets(line, sizeof(line), f)) {
      std::string fromFile(line);
      while (!fromFile.empty() && isspace(static_cast<unsigned char>(fromFile.back()))) fromFile.pop_back();
      EXPECT_EQ(fromFile, expected);
    }
    fclose(f);
  }
  std::string actual;
  char hex[3];
  for (size_t i = 0; i < PUBLIC_KEY_SIZE; i++) {
    snprintf(hex, sizeof(hex), "%02x", RELEASE_PUBLIC_KEY[i]);
    actual += hex;
  }
  EXPECT_EQ(actual, expected);
}
