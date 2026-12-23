#pragma once

#include <cstdint>

#include "FwUpdate.h"

namespace fwupdate {

// The release signing key: an uncompressed P-256 point (0x04 || X || Y).
constexpr size_t PUBLIC_KEY_SIZE = 65;
extern const uint8_t RELEASE_PUBLIC_KEY[PUBLIC_KEY_SIZE];

// True when e.sig (base64 of a DER ECDSA signature) verifies over
// signedMessage(e) with SHA-256 and the given key. Uses wolfCrypt, which the
// firmware already links for TLS.
bool verifyEntrySignature(const Entry& e, const uint8_t* publicKey);

}  // namespace fwupdate
