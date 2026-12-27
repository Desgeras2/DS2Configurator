// ds2archive.h - Dark Souls II's own archives (the host's files), read from
// the player's install with the key files the game ships beside them.
// tools/ds2archive.py is the reference; `layer_test ds2arc` proves this
// against it.
//
// The game mounts "<Stem>.bhd" with "<Stem minus Ebl>KeyCode.pem": the index
// is RSA-encrypted with that public key, 2048-bit blocks each carrying one
// byte less than they occupy. Decrypted, it is BHD5:
//   0x00 'BHD5'  0x0C header size  0x10 bucket count  0x14 bucket table
//   0x18 salt length, then the salt
//   bucket: u32 entry count, u32 offset; entry 0x20: u32 path hash, u32 size,
//   u64 data offset (in <Stem>.bdt), u64, u64 encryption record (0 = plain).
//   An encryption record: a 16-byte AES-128 key, u64 range count, then
//   (u32 begin, u32 end) per range, decrypted as ECB in whole blocks.
// The path hash (exe+0xFEF650) skips the device prefix up to ':', lowercases
// A-Z, turns '\' into '/', and folds h = h * 37 + c.
//
// The RSA step and the AES cipher are this project's own code.
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "bytes.h"

namespace souls {

uint32_t Ds2PathHash(const std::string& path);

struct Ds2Entry {
    uint32_t hash = 0, size = 0;
    uint64_t offset = 0;
    bool encrypted = false;
    uint8_t key[16] = {};
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
};

class Ds2Archive {
public:
    // gameDir: Dark Souls II's Game folder; stem: e.g. "GameDataEbl".
    bool Open(const std::string& gameDir, const std::string& stem, std::string* why = nullptr);

    const std::string& Stem() const { return stem_; }
    const Bytes& Header() const { return header_; }        // the decrypted index
    const std::vector<Ds2Entry>& Entries() const { return entries_; }
    size_t EncryptedCount() const;

    const Ds2Entry* Find(const std::string& path) const;
    const Ds2Entry* FindHash(uint32_t hash) const;
    // One entry's payload, any encrypted range decrypted.
    bool Read(const Ds2Entry& e, Bytes& out, std::string* why = nullptr) const;
    // The inverse, for a file served in place of an encrypted entry.
    static void Encrypt(const Ds2Entry& e, Bytes& data);
    static void Decrypt(const Ds2Entry& e, Bytes& data);

private:
    std::string stem_, bdt_;
    Bytes header_;
    std::vector<Ds2Entry> entries_;
    std::unordered_map<uint32_t, size_t> byHash_;
};

// The RSA step on its own, for the proofs: a PEM public key's modulus and
// exponent, and one file decrypted block by block.
bool ReadPublicKey(const std::string& pemText, Bytes& modulus, Bytes& exponent, std::string* why = nullptr);
bool RsaDecryptBlocks(const Bytes& cipher, const Bytes& modulus, const Bytes& exponent, Bytes& out,
                      std::string* why = nullptr);

}  // namespace souls
