// inflate.cpp - DEFLATE (RFC 1951) and zlib (RFC 1950), written from the RFCs.
//
// The decoder is the textbook one: canonical Huffman codes rebuilt per block,
// decoded through a 10-bit lookup table, with the canonical walk as the path
// for the rare longer codes. Every input read is bounds-checked: the bit reader
// supplies zero bits past the end, and the stream fails if it ever USED them.
#include "inflate.h"

namespace souls {
namespace {

// The bit reader: DEFLATE packs bits least-significant first.
class Bits {
public:
    Bits(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    uint32_t peek(int count) {
        if (have_ < count) fill();
        return (uint32_t)(buffer_ & ((1ull << count) - 1));
    }
    void drop(int count) { buffer_ >>= count; have_ -= count; }
    uint32_t get(int count) {
        if (!count) return 0;
        const uint32_t v = peek(count);
        drop(count);
        return v;
    }
    // Discards the bits left in the current byte (stored blocks start on one).
    void align() { drop(have_ % 8); }
    // Input bytes consumed so far, counting a partly used byte as used.
    size_t used() const { return next_ - (size_t)(have_ / 8); }
    // True once a bit past the end of the input has been consumed.
    bool overrun() const { return used() > size_; }

private:
    void fill() {
        while (have_ <= 56) {
            const uint64_t b = next_ < size_ ? data_[next_] : 0;
            ++next_;
            buffer_ |= b << have_;
            have_ += 8;
        }
    }

    const uint8_t* data_;
    size_t size_;
    size_t next_ = 0;
    uint64_t buffer_ = 0;
    int have_ = 0;
};

const int MAX_BITS = 15;
const int FAST_BITS = 10;

// One canonical Huffman code. A fast entry holds the symbol in its low 9 bits
// and the code length above them; 0 means "longer than FAST_BITS".
struct Huffman {
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[320];
    uint16_t fast[1 << FAST_BITS];

    bool build(const uint8_t* lengths, int n) {
        memset(count, 0, sizeof count);
        for (int i = 0; i < n; ++i) ++count[lengths[i]];
        count[0] = 0;
        // Over-subscribed code sets are malformed; incomplete ones are legal
        // (RFC 1951 permits a single distance code, for one).
        int left = 1;
        for (int len = 1; len <= MAX_BITS; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        uint16_t offset[MAX_BITS + 2];
        offset[1] = 0;
        for (int len = 1; len <= MAX_BITS; ++len)
            offset[len + 1] = (uint16_t)(offset[len] + count[len]);
        for (int i = 0; i < n; ++i)
            if (lengths[i]) symbol[offset[lengths[i]]++] = (uint16_t)i;

        memset(fast, 0, sizeof fast);
        int code = 0, index = 0;
        for (int len = 1; len <= FAST_BITS; ++len) {
            for (int k = 0; k < count[len]; ++k, ++code, ++index) {
                int reversed = 0;
                for (int b = 0; b < len; ++b)
                    reversed |= ((code >> b) & 1) << (len - 1 - b);
                const uint16_t entry = (uint16_t)(symbol[index] | (len << 9));
                for (int r = reversed; r < (1 << FAST_BITS); r += 1 << len)
                    fast[r] = entry;
            }
            code <<= 1;
        }
        return true;
    }

    // The next symbol, or -1 for a bit pattern no code has.
    int decode(Bits& bits) const {
        const uint16_t entry = fast[bits.peek(FAST_BITS)];
        if (entry) {
            bits.drop(entry >> 9);
            return entry & 0x1FF;
        }
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            code |= (int)bits.get(1);
            const int n = count[len];
            if (code - first < n) return symbol[index + (code - first)];
            index += n;
            first += n;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

const uint16_t LENGTH_BASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
                                  31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195,
                                  227, 258};
const uint8_t LENGTH_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t DISTANCE_BASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                    4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t DISTANCE_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// Decodes one Huffman-coded block's symbols until its end code.
bool Codes(Bits& bits, const Huffman& literals, const Huffman& distances,
           Bytes& out, size_t start, size_t limit) {
    for (;;) {
        const int sym = literals.decode(bits);
        if (sym < 0 || bits.overrun()) return false;
        if (sym < 256) {
            if (out.size() - start >= limit) return false;
            out.push_back((uint8_t)sym);
            continue;
        }
        if (sym == 256) return true;
        const int li = sym - 257;
        if (li >= 29) return false;
        const size_t length = LENGTH_BASE[li] + bits.get(LENGTH_EXTRA[li]);
        const int di = distances.decode(bits);
        if (di < 0 || di >= 30) return false;
        const size_t distance = DISTANCE_BASE[di] + bits.get(DISTANCE_EXTRA[di]);
        if (bits.overrun()) return false;
        // A back-reference may only reach into THIS stream's output.
        if (distance > out.size() - start) return false;
        if (out.size() - start + length > limit) return false;
        size_t from = out.size() - distance;
        for (size_t i = 0; i < length; ++i) out.push_back(out[from + i]);
    }
}

}  // namespace

bool Inflate(const uint8_t* in, size_t size, Bytes& out, size_t limit, size_t* used) {
    Bits bits(in, size);
    const size_t start = out.size();
    Huffman literals, distances;
    for (;;) {
        const uint32_t last = bits.get(1);
        const uint32_t type = bits.get(2);
        if (type == 0) {
            bits.align();
            const uint32_t length = bits.get(16);
            const uint32_t check = bits.get(16);
            if ((length ^ 0xFFFF) != check || bits.overrun()) return false;
            if (out.size() - start + length > limit) return false;
            for (uint32_t i = 0; i < length; ++i) out.push_back((uint8_t)bits.get(8));
            if (bits.overrun()) return false;
        } else if (type == 1) {
            uint8_t lengths[288 + 30];
            int i = 0;
            for (; i < 144; ++i) lengths[i] = 8;
            for (; i < 256; ++i) lengths[i] = 9;
            for (; i < 280; ++i) lengths[i] = 7;
            for (; i < 288; ++i) lengths[i] = 8;
            for (int d = 0; d < 30; ++d) lengths[288 + d] = 5;
            if (!literals.build(lengths, 288) || !distances.build(lengths + 288, 30))
                return false;
            if (!Codes(bits, literals, distances, out, start, limit)) return false;
        } else if (type == 2) {
            const int nlit = (int)bits.get(5) + 257;
            const int ndist = (int)bits.get(5) + 1;
            const int ncode = (int)bits.get(4) + 4;
            if (nlit > 286 || ndist > 30) return false;
            static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                              11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t lengths[320] = {};
            for (int i = 0; i < ncode; ++i) lengths[ORDER[i]] = (uint8_t)bits.get(3);
            Huffman lengthCode;
            if (!lengthCode.build(lengths, 19)) return false;
            int index = 0;
            memset(lengths, 0, sizeof lengths);
            while (index < nlit + ndist) {
                const int sym = lengthCode.decode(bits);
                if (sym < 0 || bits.overrun()) return false;
                if (sym < 16) {
                    lengths[index++] = (uint8_t)sym;
                    continue;
                }
                uint8_t value = 0;
                int repeat;
                if (sym == 16) {
                    if (!index) return false;
                    value = lengths[index - 1];
                    repeat = 3 + (int)bits.get(2);
                } else if (sym == 17) {
                    repeat = 3 + (int)bits.get(3);
                } else {
                    repeat = 11 + (int)bits.get(7);
                }
                if (index + repeat > nlit + ndist) return false;
                while (repeat--) lengths[index++] = value;
            }
            if (!lengths[256]) return false;  // a block with no end code
            if (!literals.build(lengths, nlit) || !distances.build(lengths + nlit, ndist))
                return false;
            if (!Codes(bits, literals, distances, out, start, limit)) return false;
        } else {
            return false;
        }
        if (bits.overrun()) return false;
        if (last) break;
    }
    if (used) *used = bits.used();
    return true;
}

uint32_t Adler32(const uint8_t* data, size_t size) {
    const uint32_t MOD = 65521;
    uint32_t a = 1, b = 0;
    while (size) {
        // 5552 is the most bytes that can be summed before b can overflow.
        size_t run = size < 5552 ? size : 5552;
        size -= run;
        while (run--) {
            a += *data++;
            b += a;
        }
        a %= MOD;
        b %= MOD;
    }
    return (b << 16) | a;
}

bool InflateZlib(const uint8_t* in, size_t size, Bytes& out, size_t expected) {
    if (size < 6) return false;
    const uint8_t method = in[0], flags = in[1];
    if ((method & 0x0F) != 8 || (method >> 4) > 7) return false;
    if (((method << 8) | flags) % 31) return false;
    if (flags & 0x20) return false;  // a preset dictionary: no guest uses one
    const size_t start = out.size();
    size_t used = 0;
    if (!Inflate(in + 2, size - 2, out, expected, &used)) return false;
    if (out.size() - start != expected) return false;
    const size_t tail = 2 + used;
    if (tail + 4 > size) return false;
    const uint32_t stated = ((uint32_t)in[tail] << 24) | ((uint32_t)in[tail + 1] << 16) |
                            ((uint32_t)in[tail + 2] << 8) | in[tail + 3];
    return stated == Adler32(out.data() + start, expected);
}

}  // namespace souls
