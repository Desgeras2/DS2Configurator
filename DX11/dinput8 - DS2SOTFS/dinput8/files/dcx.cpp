// dcx.cpp - see dcx.h for the three forms and where they were measured.
#include "dcx.h"

#include "inflate.h"

namespace souls {
namespace {

const size_t MAX_OUTPUT = (size_t)1 << 31;  // no guest file comes near 2 GB

bool Fail(std::string* why, const char* text) {
    if (why) *why = text;
    return false;
}

// The EgdT table's blocks, appended to `out`.
bool Edge(Reader& r, size_t table, size_t expected, Bytes& out, std::string* why) {
    if (!r.tag_at(table, "EgdT", 4)) return Fail(why, "EDGE: no EgdT table");
    r.seek(table + 4);
    const uint32_t version = r.u32();
    const uint32_t headerSize = r.u32();
    const uint32_t entrySize = r.u32();
    const uint32_t blockSize = r.u32();
    const uint32_t lastSize = r.u32();
    const uint32_t blocksAt = r.u32();
    const uint32_t count = r.u32();
    if (!r.ok()) return Fail(why, "EDGE: truncated table");
    // Every one of the 3,369 files carries these values; anything else is a
    // variant nobody has measured, and is refused rather than guessed at.
    if (version != 0x00010100 || headerSize != 0x24 || entrySize != 0x10 ||
        blockSize != 0x10000)
        return Fail(why, "EDGE: a table layout not measured yet");
    if (!count || (size_t)(count - 1) * blockSize + lastSize != expected)
        return Fail(why, "EDGE: block sizes do not add up to the stated size");
    out.reserve(expected);
    for (uint32_t i = 0; i < count; ++i) {
        r.seek(table + headerSize + (size_t)i * entrySize);
        const uint64_t offset = r.u64();
        const uint32_t stored = r.u32();
        const uint32_t deflated = r.u32();
        if (!r.ok()) return Fail(why, "EDGE: truncated block entry");
        const size_t want = i + 1 == count ? lastSize : blockSize;
        const uint64_t at = (uint64_t)table + blocksAt + offset;
        if (at > r.size() || stored > r.size() - at)
            return Fail(why, "EDGE: a block runs past the end of the file");
        const uint8_t* block = r.data() + at;
        const size_t before = out.size();
        if (deflated == 1) {
            if (!Inflate(block, stored, out, want)) return Fail(why, "EDGE: a bad block");
        } else if (deflated == 0) {
            out.insert(out.end(), block, block + stored);
        } else {
            return Fail(why, "EDGE: a block flag not measured yet");
        }
        if (out.size() - before != want) return Fail(why, "EDGE: a block of the wrong size");
    }
    return true;
}

}  // namespace

bool IsCompressed(const uint8_t* data, size_t size) {
    return size >= 8 && (memcmp(data, "DCX\0", 4) == 0 ||
                         (memcmp(data, "DCP\0", 4) == 0 && memcmp(data + 4, "DFLT", 4) == 0));
}

bool Decompress(const uint8_t* data, size_t size, Bytes& out, Packing* packing,
                std::string* why) {
    out.clear();
    if (packing) *packing = Packing::None;
    Reader r(data, size, Order::Big);

    if (r.tag_at(0, "DCP\0", 4)) {
        if (!r.tag_at(4, "DFLT", 4)) return Fail(why, "DCP: a method not measured yet");
        const size_t dcs = r.u32_at(8);
        if (!r.tag_at(dcs, "DCS\0", 4)) return Fail(why, "DCP: no DCS block");
        const uint32_t expected = r.u32_at(dcs + 4);
        const uint32_t stored = r.u32_at(dcs + 8);
        const size_t at = dcs + 12;
        if (!r.ok() || at > size || stored > size - at || expected > MAX_OUTPUT)
            return Fail(why, "DCP: sizes run past the end of the file");
        if (!InflateZlib(data + at, stored, out, expected)) return Fail(why, "DCP: bad stream");
        if (packing) *packing = Packing::DcpDeflate;
        return true;
    }

    if (!r.tag_at(0, "DCX\0", 4)) {
        out.assign(data, data + size);
        return true;
    }
    const size_t dcs = r.u32_at(0x08);
    const size_t dcp = r.u32_at(0x0C);
    if (!r.tag_at(dcs, "DCS\0", 4) || !r.tag_at(dcp, "DCP\0", 4))
        return Fail(why, "DCX: no DCS or DCP block");
    const uint32_t expected = r.u32_at(dcs + 4);
    const uint32_t stored = r.u32_at(dcs + 8);
    const size_t dca = dcp + r.u32_at(dcp + 8);
    if (!r.ok() || !r.tag_at(dca, "DCA\0", 4)) return Fail(why, "DCX: no DCA block");
    const size_t at = dca + r.u32_at(dca + 4);
    if (!r.ok() || expected > MAX_OUTPUT) return Fail(why, "DCX: truncated header");

    if (r.tag_at(dcp + 4, "DFLT", 4)) {
        if (at > size || stored > size - at) return Fail(why, "DCX: data runs past the end");
        if (!InflateZlib(data + at, stored, out, expected)) return Fail(why, "DCX: bad stream");
        if (packing) *packing = Packing::DcxDeflate;
        return true;
    }
    if (r.tag_at(dcp + 4, "EDGE", 4)) {
        if (!Edge(r, dca + 8, expected, out, why)) return false;
        if (packing) *packing = Packing::DcxEdge;
        return true;
    }
    // Dark Souls III, Sekiro and Elden Ring use other methods; none of the
    // priority games does, so they are refused by name rather than guessed at.
    return Fail(why, "DCX: a compression method this layer does not read");
}

}  // namespace souls
