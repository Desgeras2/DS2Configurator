// aes.cpp - see aes.h. The S-box is generated from its definition (the
// multiplicative inverse in GF(2^8) followed by the affine map), not copied.
#include "aes.h"

#include <cstring>

namespace souls {

namespace {

struct Tables {
    uint8_t sbox[256], inv[256];
    Tables() {
        // Walk p over GF(2^8)* by multiplying by 3 and q by its inverse (1/3),
        // so q is always p's inverse; then apply the affine transformation.
        uint8_t p = 1, q = 1;
        do {
            p = (uint8_t)(p ^ (uint8_t)(p << 1) ^ (p & 0x80 ? 0x1B : 0));
            q ^= (uint8_t)(q << 1);
            q ^= (uint8_t)(q << 2);
            q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            const uint8_t x = (uint8_t)(q ^ Rotl(q, 1) ^ Rotl(q, 2) ^ Rotl(q, 3) ^ Rotl(q, 4));
            sbox[p] = (uint8_t)(x ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; ++i) inv[sbox[i]] = (uint8_t)i;
    }
    static uint8_t Rotl(uint8_t v, int n) { return (uint8_t)((v << n) | (v >> (8 - n))); }
};

const Tables& T() {
    static const Tables t;
    return t;
}

uint8_t Xtime(uint8_t a) { return (uint8_t)((a << 1) ^ (a & 0x80 ? 0x1B : 0)); }

uint8_t Mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = Xtime(a);
        b >>= 1;
    }
    return r;
}

void AddRoundKey(uint8_t s[16], const uint8_t* k) {
    for (int i = 0; i < 16; ++i) s[i] ^= k[i];
}

// The state is column-major: byte (row r, column c) is s[4c + r].
void ShiftRows(uint8_t s[16], bool inverse) {
    uint8_t t[16];
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            const int from = inverse ? (c - r + 4) % 4 : (c + r) % 4;
            t[4 * c + r] = s[4 * from + r];
        }
    memcpy(s, t, 16);
}

void MixColumns(uint8_t s[16], bool inverse) {
    for (int c = 0; c < 4; ++c) {
        uint8_t* col = s + 4 * c;
        const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        if (!inverse) {
            col[0] = (uint8_t)(Mul(a0, 2) ^ Mul(a1, 3) ^ a2 ^ a3);
            col[1] = (uint8_t)(a0 ^ Mul(a1, 2) ^ Mul(a2, 3) ^ a3);
            col[2] = (uint8_t)(a0 ^ a1 ^ Mul(a2, 2) ^ Mul(a3, 3));
            col[3] = (uint8_t)(Mul(a0, 3) ^ a1 ^ a2 ^ Mul(a3, 2));
        } else {
            col[0] = (uint8_t)(Mul(a0, 14) ^ Mul(a1, 11) ^ Mul(a2, 13) ^ Mul(a3, 9));
            col[1] = (uint8_t)(Mul(a0, 9) ^ Mul(a1, 14) ^ Mul(a2, 11) ^ Mul(a3, 13));
            col[2] = (uint8_t)(Mul(a0, 13) ^ Mul(a1, 9) ^ Mul(a2, 14) ^ Mul(a3, 11));
            col[3] = (uint8_t)(Mul(a0, 11) ^ Mul(a1, 13) ^ Mul(a2, 9) ^ Mul(a3, 14));
        }
    }
}

}  // namespace

bool Aes::SetKey(const uint8_t* key, size_t size) {
    if (size != 16 && size != 24 && size != 32) return false;
    const int nk = (int)size / 4;
    rounds_ = nk + 6;
    const int words = 4 * (rounds_ + 1);
    memcpy(roundKeys_, key, size);
    uint8_t rcon = 1;
    for (int i = nk; i < words; ++i) {
        uint8_t t[4];
        memcpy(t, roundKeys_ + 4 * (i - 1), 4);
        if (i % nk == 0) {
            const uint8_t first = t[0];
            t[0] = (uint8_t)(T().sbox[t[1]] ^ rcon);
            t[1] = T().sbox[t[2]];
            t[2] = T().sbox[t[3]];
            t[3] = T().sbox[first];
            rcon = Xtime(rcon);
        } else if (nk > 6 && i % nk == 4) {
            for (int k = 0; k < 4; ++k) t[k] = T().sbox[t[k]];
        }
        for (int k = 0; k < 4; ++k) roundKeys_[4 * i + k] = (uint8_t)(roundKeys_[4 * (i - nk) + k] ^ t[k]);
    }
    return true;
}

void Aes::EncryptBlock(const uint8_t in[16], uint8_t out[16]) const {
    uint8_t s[16];
    memcpy(s, in, 16);
    AddRoundKey(s, roundKeys_);
    for (int round = 1; round <= rounds_; ++round) {
        for (auto& b : s) b = T().sbox[b];
        ShiftRows(s, false);
        if (round != rounds_) MixColumns(s, false);
        AddRoundKey(s, roundKeys_ + 16 * round);
    }
    memcpy(out, s, 16);
}

void Aes::DecryptBlock(const uint8_t in[16], uint8_t out[16]) const {
    uint8_t s[16];
    memcpy(s, in, 16);
    AddRoundKey(s, roundKeys_ + 16 * rounds_);
    for (int round = rounds_ - 1; round >= 0; --round) {
        ShiftRows(s, true);
        for (auto& b : s) b = T().inv[b];
        AddRoundKey(s, roundKeys_ + 16 * round);
        if (round) MixColumns(s, true);
    }
    memcpy(out, s, 16);
}

void Aes::EncryptEcb(uint8_t* data, size_t size) const {
    for (size_t at = 0; at + 16 <= size; at += 16) EncryptBlock(data + at, data + at);
}

void Aes::DecryptEcb(uint8_t* data, size_t size) const {
    for (size_t at = 0; at + 16 <= size; at += 16) DecryptBlock(data + at, data + at);
}

}  // namespace souls
