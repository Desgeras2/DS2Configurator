// ds2archive.cpp - see ds2archive.h.
#include "ds2archive.h"

#include <algorithm>
#include <fstream>

#include "aes.h"

namespace souls {

namespace {

bool Refuse(std::string* why, const std::string& reason) {
    if (why) *why = reason;
    return false;
}

bool ReadWhole(const std::string& path, Bytes& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    out.resize((size_t)in.tellg());
    in.seekg(0);
    in.read((char*)out.data(), (std::streamsize)out.size());
    return (bool)in;
}

// ---- base64 and DER -------------------------------------------------------

bool Base64(const std::string& text, Bytes& out) {
    uint32_t acc = 0;
    int bits = 0;
    for (char ch : text) {
        int v;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
        else if (ch == '+') v = 62;
        else if (ch == '/') v = 63;
        else if (ch == '=' || ch == '\r' || ch == '\n' || ch == ' ' || ch == '\t') continue;
        else return false;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)(acc >> bits));
        }
    }
    return true;
}

// One DER tag-length-value at `at`: the value's span.
bool Tlv(const Bytes& b, size_t at, size_t& valueAt, size_t& valueLen, size_t& next) {
    if (at + 2 > b.size()) return false;
    size_t len = b[at + 1], i = at + 2;
    if (len & 0x80) {
        const size_t k = len & 0x7F;
        if (!k || k > 4 || i + k > b.size()) return false;
        len = 0;
        for (size_t j = 0; j < k; ++j) len = len << 8 | b[i + j];
        i += k;
    }
    if (i + len > b.size()) return false;
    valueAt = i;
    valueLen = len;
    next = i + len;
    return true;
}

// ---- big numbers: Montgomery multiplication over 32-bit limbs ------------

using Limbs = std::vector<uint32_t>;  // least significant first

Limbs FromBig(const uint8_t* b, size_t n, size_t limbs) {
    Limbs out(limbs, 0);
    for (size_t i = 0; i < n; ++i) {
        const size_t bit = (n - 1 - i) * 8;
        if (bit / 32 < limbs) out[bit / 32] |= (uint32_t)b[i] << (bit % 32);
    }
    return out;
}

bool GreaterEq(const uint32_t* a, const Limbs& n, size_t k, uint32_t top) {
    if (top) return true;
    for (size_t i = k; i-- > 0;) {
        if (a[i] != n[i]) return a[i] > n[i];
    }
    return true;
}

void Subtract(uint32_t* a, const Limbs& n, size_t k) {
    uint64_t borrow = 0;
    for (size_t i = 0; i < k; ++i) {
        const uint64_t d = (uint64_t)a[i] - n[i] - borrow;
        a[i] = (uint32_t)d;
        borrow = (d >> 32) & 1;
    }
}

struct Montgomery {
    Limbs n;
    size_t k = 0;
    uint32_t n0 = 0;  // -n^-1 mod 2^32
    Limbs r2;         // R^2 mod n, R = 2^(32k)

    explicit Montgomery(const Limbs& modulus) : n(modulus), k(modulus.size()) {
        uint32_t inv = 1;  // Newton: inv = n[0]^-1 mod 2^32
        for (int i = 0; i < 5; ++i) inv *= 2 - n[0] * inv;
        n0 = (uint32_t)(0 - inv);
        // R^2 mod n by doubling 1, reduced each time: 2 * 32k doublings.
        Limbs x(k, 0);
        x[0] = 1;
        for (size_t d = 0; d < 64 * k; ++d) {
            uint32_t carry = 0;
            for (size_t i = 0; i < k; ++i) {
                const uint32_t next = x[i] >> 31;
                x[i] = x[i] << 1 | carry;
                carry = next;
            }
            if (GreaterEq(x.data(), n, k, carry)) Subtract(x.data(), n, k);
        }
        r2 = x;
    }

    // a * b * R^-1 mod n (CIOS).
    Limbs Mul(const Limbs& a, const Limbs& b) const {
        std::vector<uint32_t> t(k + 2, 0);
        for (size_t i = 0; i < k; ++i) {
            uint64_t c = 0;
            for (size_t j = 0; j < k; ++j) {
                const uint64_t s = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c;
                t[j] = (uint32_t)s;
                c = s >> 32;
            }
            uint64_t s = (uint64_t)t[k] + c;
            t[k] = (uint32_t)s;
            t[k + 1] = (uint32_t)(s >> 32);
            const uint32_t m = t[0] * n0;
            s = (uint64_t)t[0] + (uint64_t)m * n[0];
            c = s >> 32;
            for (size_t j = 1; j < k; ++j) {
                s = (uint64_t)t[j] + (uint64_t)m * n[j] + c;
                t[j - 1] = (uint32_t)s;
                c = s >> 32;
            }
            s = (uint64_t)t[k] + c;
            t[k - 1] = (uint32_t)s;
            t[k] = t[k + 1] + (uint32_t)(s >> 32);
        }
        if (GreaterEq(t.data(), n, k, t[k])) Subtract(t.data(), n, k);
        return Limbs(t.begin(), t.begin() + k);
    }

    Limbs Pow(const Limbs& base, const Bytes& exponent) const {
        Limbs one(k, 0);
        one[0] = 1;
        const Limbs b = Mul(base, r2);
        Limbs x = Mul(one, r2);
        bool started = false;
        for (uint8_t byte : exponent)
            for (int bit = 7; bit >= 0; --bit) {
                if (started) x = Mul(x, x);
                if ((byte >> bit) & 1) {
                    x = Mul(x, b);
                    started = true;
                }
            }
        return Mul(x, one);
    }
};

}  // namespace

uint32_t Ds2PathHash(const std::string& path) {
    const size_t colon = path.find(':');
    uint32_t h = 0;
    for (size_t i = colon == std::string::npos ? 0 : colon + 1; i < path.size(); ++i) {
        uint32_t c = (uint8_t)path[i];
        if (c >= 0x41 && c <= 0x5A) c += 0x20;
        else if (c == 0x5C) c = 0x2F;
        h = h * 37 + c;
    }
    return h;
}

bool ReadPublicKey(const std::string& pem, Bytes& modulus, Bytes& exponent, std::string* why) {
    const size_t begin = pem.find("-----BEGIN");
    const size_t bodyAt = begin == std::string::npos ? begin : pem.find("-----", begin + 10);
    const size_t end = bodyAt == std::string::npos ? bodyAt : pem.find("-----END", bodyAt + 5);
    if (end == std::string::npos) return Refuse(why, "no PEM body");
    Bytes der;
    if (!Base64(pem.substr(bodyAt + 5, end - bodyAt - 5), der)) return Refuse(why, "PEM body is not base64");
    size_t seqAt, seqLen, next, nAt, nLen, eAt, eLen;
    if (!Tlv(der, 0, seqAt, seqLen, next) || !Tlv(der, seqAt, nAt, nLen, next) || !Tlv(der, next, eAt, eLen, next))
        return Refuse(why, "not a PKCS#1 RSA public key");
    // Leading zero bytes carry no value.
    while (nLen > 1 && !der[nAt]) { ++nAt; --nLen; }
    while (eLen > 1 && !der[eAt]) { ++eAt; --eLen; }
    modulus.assign(der.begin() + nAt, der.begin() + nAt + nLen);
    exponent.assign(der.begin() + eAt, der.begin() + eAt + eLen);
    return true;
}

bool RsaDecryptBlocks(const Bytes& cipher, const Bytes& modulus, const Bytes& exponent, Bytes& out, std::string* why) {
    out.clear();
    if (modulus.empty() || !(modulus.back() & 1)) return Refuse(why, "an RSA modulus must be odd");
    size_t bits = modulus.size() * 8;
    for (uint8_t top = modulus[0]; !(top & 0x80) && bits; top <<= 1) --bits;
    const size_t block = (bits + 7) / 8;
    if (cipher.size() % block) return Refuse(why, "not a whole number of RSA blocks");
    const size_t limbs = (block + 3) / 4;
    const Montgomery mont(FromBig(modulus.data(), modulus.size(), limbs));
    for (size_t at = 0; at < cipher.size(); at += block) {
        const Limbs m = mont.Pow(FromBig(cipher.data() + at, block, limbs), exponent);
        // Big-endian, `block` bytes, the first dropped: each block carries one
        // byte less than it occupies.
        for (size_t i = 1; i < block; ++i) {
            const size_t bit = (block - 1 - i) * 8;
            out.push_back((uint8_t)(m[bit / 32] >> (bit % 32)));
        }
    }
    return true;
}

bool Ds2Archive::Open(const std::string& gameDir, const std::string& stem, std::string* why) {
    stem_ = stem;
    entries_.clear();
    byHash_.clear();
    std::string keyStem = stem;
    const size_t ebl = keyStem.find("Ebl");
    if (ebl != std::string::npos) keyStem.replace(ebl, 3, "KeyCode");
    Bytes pem, cipher, modulus, exponent;
    if (!ReadWhole(gameDir + "/" + keyStem + ".pem", pem)) return Refuse(why, "no key file for " + stem);
    if (!ReadWhole(gameDir + "/" + stem + ".bhd", cipher)) return Refuse(why, "no index for " + stem);
    bdt_ = gameDir + "/" + stem + ".bdt";
    if (!ReadPublicKey(std::string(pem.begin(), pem.end()), modulus, exponent, why)) return false;
    if (!RsaDecryptBlocks(cipher, modulus, exponent, header_, why)) return false;
    Reader r(header_);
    if (!r.tag_at(0, "BHD5", 4)) return Refuse(why, "decrypted index is not BHD5");
    const uint32_t buckets = r.u32_at(0x10), table = r.u32_at(0x14);
    for (uint32_t b = 0; b < buckets; ++b) {
        const uint32_t count = r.u32_at(table + (size_t)b * 8), at = r.u32_at(table + (size_t)b * 8 + 4);
        for (uint32_t i = 0; i < count && r.ok(); ++i) {
            const size_t rec = at + (size_t)i * 0x20;
            Ds2Entry e;
            e.hash = r.u32_at(rec);
            e.size = r.u32_at(rec + 4);
            e.offset = r.u64_at(rec + 8);
            const uint64_t crypto = r.u64_at(rec + 0x18);
            if (crypto) {
                if (crypto + 0x18 > header_.size()) return Refuse(why, "an encryption record past the index");
                e.encrypted = true;
                memcpy(e.key, header_.data() + crypto, 16);
                const uint64_t n = r.u64_at((size_t)crypto + 0x10);
                for (uint64_t k = 0; k < n && r.ok(); ++k) {
                    const size_t p = (size_t)crypto + 0x18 + (size_t)k * 8;
                    e.ranges.emplace_back(r.u32_at(p), r.u32_at(p + 4));
                }
            }
            byHash_[e.hash] = entries_.size();
            entries_.push_back(std::move(e));
        }
    }
    return r.ok() || Refuse(why, "the index runs past its end");
}

size_t Ds2Archive::EncryptedCount() const {
    // By hash, as the reference's crypto dictionary counts them.
    std::unordered_map<uint32_t, bool> seen;
    for (const auto& e : entries_)
        if (e.encrypted) seen[e.hash] = true;
    return seen.size();
}

const Ds2Entry* Ds2Archive::FindHash(uint32_t hash) const {
    const auto it = byHash_.find(hash);
    return it == byHash_.end() ? nullptr : &entries_[it->second];
}

const Ds2Entry* Ds2Archive::Find(const std::string& path) const { return FindHash(Ds2PathHash(path)); }

static void Transform(const Ds2Entry& e, Bytes& data, bool encrypt) {
    if (!e.encrypted) return;
    Aes aes;
    aes.SetKey(e.key, 16);
    for (const auto& range : e.ranges) {
        const size_t end = std::min<size_t>(range.second, data.size());
        if (end <= range.first) continue;
        const size_t length = (end - range.first) / 16 * 16;
        if (encrypt) aes.EncryptEcb(data.data() + range.first, length);
        else aes.DecryptEcb(data.data() + range.first, length);
    }
}

void Ds2Archive::Encrypt(const Ds2Entry& e, Bytes& data) { Transform(e, data, true); }
void Ds2Archive::Decrypt(const Ds2Entry& e, Bytes& data) { Transform(e, data, false); }

bool Ds2Archive::Read(const Ds2Entry& e, Bytes& out, std::string* why) const {
    std::ifstream in(bdt_, std::ios::binary);
    if (!in) return Refuse(why, "no data file for " + stem_);
    in.seekg((std::streamoff)e.offset);
    out.resize(e.size);
    in.read((char*)out.data(), (std::streamsize)e.size);
    if (!in) return Refuse(why, "an entry past the data file");
    // The reference decrypts by hash, so a repeated hash uses the record the
    // index keeps for it (the last).
    const Ds2Entry* crypto = FindHash(e.hash);
    Decrypt(crypto ? *crypto : e, out);
    return true;
}

}  // namespace souls
