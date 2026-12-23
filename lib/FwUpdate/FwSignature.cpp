#include "FwSignature.h"

#include <Memory.h>
// clang-format off
#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/settings.h>
// clang-format on
#include <wolfssl/wolfcrypt/coding.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <cstring>

namespace fwupdate {

// From /scratch/mr_tbot/tmp/ota-design/fw-signing-p256.pub.hex (contract v1).
const uint8_t RELEASE_PUBLIC_KEY[PUBLIC_KEY_SIZE] = {
    0x04, 0xd6, 0x29, 0xc0, 0x19, 0xa6, 0x56, 0xab, 0x30, 0xe7, 0xc7, 0xaf, 0xe9, 0x90, 0xd3, 0x8b, 0x06,
    0x04, 0xfd, 0xdb, 0x1e, 0x34, 0xfe, 0x2d, 0x0e, 0x45, 0x58, 0xbe, 0x85, 0x45, 0x58, 0x8a, 0x90, 0x3f,
    0x41, 0x6c, 0x2a, 0xaa, 0x86, 0xc3, 0x0b, 0xb4, 0x43, 0x82, 0xfd, 0x8e, 0xaf, 0xe9, 0x7d, 0x31, 0xe1,
    0x11, 0xad, 0x7e, 0xc1, 0xd1, 0x3a, 0xb7, 0x8b, 0x02, 0x7c, 0xd7, 0x4b, 0x7e, 0xa3};

bool verifyEntrySignature(const Entry& e, const uint8_t* publicKey) {
  const size_t sigB64Len = strnlen(e.sig, sizeof(e.sig));
  if (sigB64Len == 0 || sigB64Len > MAX_SIG_B64) return false;
  byte der[80];
  word32 derLen = sizeof(der);
  if (Base64_Decode(reinterpret_cast<const byte*>(e.sig), static_cast<word32>(sigB64Len), der, &derLen) != 0) {
    return false;
  }

  const std::string msg = signedMessage(e);
  byte hash[WC_SHA256_DIGEST_SIZE];
  if (wc_Sha256Hash(reinterpret_cast<const byte*>(msg.data()), static_cast<word32>(msg.size()), hash) != 0) {
    return false;
  }

  // ecc_key holds several big-number points: heap, not the caller's stack.
  auto key = makeUniqueNoThrow<ecc_key>();
  if (!key || wc_ecc_init(key.get()) != 0) return false;
  int valid = 0;
  const bool ok = wc_ecc_import_x963_ex(publicKey, PUBLIC_KEY_SIZE, key.get(), ECC_SECP256R1) == 0 &&
                  wc_ecc_verify_hash(der, derLen, hash, sizeof(hash), &valid, key.get()) == 0 && valid == 1;
  wc_ecc_free(key.get());
  return ok;
}

}  // namespace fwupdate
