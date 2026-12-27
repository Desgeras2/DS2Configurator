// aes.h - AES (128, 192, 256-bit keys), block and ECB, written from the
// published algorithm (FIPS-197). tools/aes.py is the reference; both are
// checked against FIPS-197's own test vectors (`layer_test aes`).
//
// Dark Souls II encrypts parts of some archive entries (its per-map params
// among them) with AES-128 in ECB, the key carried in the archive's own
// header. This reads the player's own files; nothing here defeats a
// protection, and no outside cipher code is used.
#pragma once

#include <cstddef>
#include <cstdint>

namespace souls {

class Aes {
public:
    // key: 16, 24 or 32 bytes. Returns false for any other length.
    bool SetKey(const uint8_t* key, size_t size);
    void EncryptBlock(const uint8_t in[16], uint8_t out[16]) const;
    void DecryptBlock(const uint8_t in[16], uint8_t out[16]) const;
    // In place, whole blocks only (size is rounded down to 16).
    void EncryptEcb(uint8_t* data, size_t size) const;
    void DecryptEcb(uint8_t* data, size_t size) const;

private:
    uint8_t roundKeys_[240] = {};
    int rounds_ = 0;
};

}  // namespace souls
