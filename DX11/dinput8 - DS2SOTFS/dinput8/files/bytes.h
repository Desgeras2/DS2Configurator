// bytes.h - bounds-checked reading of a guest game's files, in either byte order.
//
// Every guest format is read through this, because the guest games disagree on
// byte order: Demon's Souls is a PlayStation 3 game and big-endian throughout,
// Dark Souls Remastered and Bloodborne are little-endian, and several containers
// state their own order in a header byte. So byte order is a property of each
// read, never an assumption of the reader.
//
// A read that would run past the end does not throw and does not fault: it
// returns zero and marks the reader failed, and the caller checks `ok()` once
// at the end of a structure. A format reader that forgets to check still cannot
// read out of bounds.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace souls {

using Bytes = std::vector<uint8_t>;

enum class Order { Little, Big };

// float32 <-> double, keeping a signaling NaN signaling. The hardware
// conversion sets a NaN's quiet bit; the Python references (3.14) do not, and
// the games' data has signaling NaNs in it (Blighttown's pieces carry
// 7F9263F9 in their positions), so a value that is stored, computed with and
// stored again must come back with the file's own bits.
inline double F32ToDouble(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    double d = (double)f;
    if ((b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) && !(b & 0x400000u)) {
        uint64_t x;
        memcpy(&x, &d, 8);
        x &= ~(1ull << 51);
        memcpy(&d, &x, 8);
    }
    return d;
}

inline float DoubleToF32(double d) {
    uint64_t x;
    memcpy(&x, &d, 8);
    float f = (float)d;
    if ((x & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (x & 0xFFFFFFFFFFFFFull) && !(x & (1ull << 51))) {
        uint32_t b;
        memcpy(&b, &f, 4);
        b &= ~0x400000u;
        memcpy(&f, &b, 4);
    }
    return f;
}

// UTF-16 code units to UTF-8.
inline std::string Utf8(const std::u16string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 &&
            s[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            ++i;
        }
        if (c < 0x80) {
            out.push_back((char)c);
        } else if (c < 0x800) {
            out.push_back((char)(0xC0 | (c >> 6)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back((char)(0xE0 | (c >> 12)));
            out.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (c >> 18)));
            out.push_back((char)(0x80 | ((c >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

class Reader {
public:
    Reader(const uint8_t* data, size_t size, Order order = Order::Little)
        : data_(data), size_(size), order_(order) {}
    explicit Reader(const Bytes& bytes, Order order = Order::Little)
        : Reader(bytes.data(), bytes.size(), order) {}

    Order order() const { return order_; }
    void set_order(Order order) { order_ = order; }
    size_t size() const { return size_; }
    size_t pos() const { return pos_; }
    bool ok() const { return ok_; }
    void fail() { ok_ = false; }
    const uint8_t* data() const { return data_; }

    // Moves to an absolute offset; an offset past the end fails the reader.
    void seek(size_t at) {
        if (at > size_) { ok_ = false; pos_ = size_; return; }
        pos_ = at;
    }
    void skip(size_t count) { seek(pos_ + count); }
    bool has(size_t count) const { return count <= size_ - pos_; }

    uint8_t u8() { uint8_t v = 0; take(&v, 1, false); return v; }
    uint16_t u16() { uint16_t v = 0; take(&v, 2, true); return v; }
    uint32_t u32() { uint32_t v = 0; take(&v, 4, true); return v; }
    uint64_t u64() { uint64_t v = 0; take(&v, 8, true); return v; }
    int32_t i32() { return (int32_t)u32(); }
    float f32() { uint32_t b = u32(); float v; memcpy(&v, &b, 4); return v; }
    double f64() { uint64_t b = u64(); double v; memcpy(&v, &b, 8); return v; }

    // The same reads at an absolute offset, leaving the position alone.
    uint8_t u8_at(size_t at) { Keep k(*this, at); return u8(); }
    uint16_t u16_at(size_t at) { Keep k(*this, at); return u16(); }
    uint32_t u32_at(size_t at) { Keep k(*this, at); return u32(); }
    int32_t i32_at(size_t at) { return (int32_t)u32_at(at); }
    uint64_t u64_at(size_t at) { Keep k(*this, at); return u64(); }

    // True when the bytes at `at` are exactly `tag` (no read past the end).
    bool tag_at(size_t at, const char* tag, size_t length) const {
        return at <= size_ && length <= size_ - at && memcmp(data_ + at, tag, length) == 0;
    }

    // A NUL-terminated single-byte string at `at` (Shift-JIS or ASCII, as the
    // file stored it; no conversion). Fails the reader if no NUL is found.
    std::string cstring_at(size_t at) {
        if (at >= size_) { ok_ = false; return std::string(); }
        const void* end = memchr(data_ + at, 0, size_ - at);
        if (!end) { ok_ = false; return std::string(); }
        return std::string((const char*)data_ + at, (const char*)end);
    }

    // A NUL-terminated UTF-16 string at `at`, in the reader's byte order.
    std::u16string wstring_at(size_t at) {
        std::u16string out;
        Keep k(*this, at);
        for (;;) {
            if (!has(2)) { ok_ = false; return std::u16string(); }
            const uint16_t c = u16();
            if (!c) return out;
            out.push_back((char16_t)c);
        }
    }

private:
    // Restores the position when a positional read finishes.
    struct Keep {
        Reader& r; size_t saved;
        Keep(Reader& reader, size_t at) : r(reader), saved(reader.pos_) { r.seek(at); }
        ~Keep() { r.pos_ = saved; }
    };

    void take(void* out, size_t count, bool swap) {
        if (!has(count)) { ok_ = false; pos_ = size_; return; }
        memcpy(out, data_ + pos_, count);
        pos_ += count;
        if (swap && order_ == Order::Big) {
            uint8_t* b = (uint8_t*)out;
            for (size_t i = 0; i < count / 2; ++i) {
                const uint8_t t = b[i];
                b[i] = b[count - 1 - i];
                b[count - 1 - i] = t;
            }
        }
    }

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    Order order_;
    bool ok_ = true;
};

}  // namespace souls
