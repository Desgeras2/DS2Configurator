// bnd.cpp - see bnd.h for the layouts and where they were measured.
#include "bnd.h"

#include <cstring>

namespace souls {
namespace {

bool Fail(std::string* why, const std::string& text) {
    if (why) *why = text;
    return false;
}

uint8_t Reverse(uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) r |= (uint8_t)(((b >> i) & 1) << (7 - i));
    return r;
}

// BND3 and BHF3: the index is `index`, the data lives in `payload`.
bool Read3(const uint8_t* index, size_t indexSize, const uint8_t* payload,
           size_t payloadSize, std::vector<BndEntry>& out, std::string* why) {
    if (indexSize < 0x20) return Fail(why, "BND3: shorter than its header");
    Reader r(index, indexSize, index[0x0D] ? Order::Big : Order::Little);
    uint8_t format = index[0x0C];
    if (index[0x0E]) format = Reverse(format);
    // The formats measured. 0x70 and 0x74 carry full source paths as names;
    // 0x54 (Dark Souls Remastered's material and shader archives, 4 of 2,674)
    // carries bare file names, with the same 0x18-byte entry - its sixth field
    // repeats the size in all 581 entries of Mtd.mtdbnd. Others exist in the
    // lineage and are refused until a guest file that uses one is measured.
    if (format != 0x70 && format != 0x74 && format != 0x54)
        return Fail(why, "BND3: format byte not measured yet");
    const uint32_t count = r.u32_at(0x10);
    const size_t stride = (format & 0x04) ? 0x18 : 0x14;
    if (!r.ok() || count > (indexSize - 0x20) / stride)
        return Fail(why, "BND3: more entries than the file holds");
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        r.seek(0x20 + (size_t)i * stride);
        r.u32();  // flags
        BndEntry e;
        e.size = r.u32();
        const uint32_t offset = r.u32();
        e.id = r.i32();
        const uint32_t nameAt = r.u32();
        if (format & 0x04) {
            if (r.u32() != e.size) return Fail(why, "BND3: an entry's two sizes disagree");
        }
        if (!r.ok()) return Fail(why, "BND3: truncated entry table");
        if (offset > payloadSize || e.size > payloadSize - offset)
            return Fail(why, "BND3: an entry runs past the end of its data");
        e.data = payload + offset;
        e.name = r.cstring_at(nameAt);
        if (!r.ok()) return Fail(why, "BND3: an entry name runs past the end");
        out.push_back(std::move(e));
    }
    return true;
}

// BND4 and BHF4.
bool Read4(const uint8_t* index, size_t indexSize, const uint8_t* payload,
           size_t payloadSize, std::vector<BndEntry>& out, std::string* why) {
    if (indexSize < 0x40) return Fail(why, "BND4: shorter than its header");
    if (index[0x09]) return Fail(why, "BND4: big-endian - not measured yet");
    Reader r(index, indexSize, Order::Little);
    const uint32_t count = r.u32_at(0x0C);
    const uint64_t headerSize = r.u64_at(0x10);
    const uint64_t entrySize = r.u64_at(0x20);
    const bool utf16 = index[0x30] != 0;
    if (entrySize != 0x24 && entrySize != 0x18)
        return Fail(why, "BND4: an entry size not measured yet");
    if (!r.ok() || headerSize > indexSize ||
        count > (indexSize - headerSize) / entrySize)
        return Fail(why, "BND4: more entries than the file holds");
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        r.seek((size_t)(headerSize + i * entrySize));
        r.u32();  // flags
        r.u32();  // -1
        BndEntry e;
        const uint64_t size = r.u64();
        uint32_t offset, nameAt;
        if (entrySize == 0x24) {
            r.u64();  // uncompressed size
            offset = r.u32();
            e.id = r.i32();
            nameAt = r.u32();
        } else {
            offset = r.u32();
            nameAt = r.u32();
        }
        if (!r.ok()) return Fail(why, "BND4: truncated entry table");
        if (offset > payloadSize || size > payloadSize - offset)
            return Fail(why, "BND4: an entry runs past the end of its data");
        e.size = (size_t)size;
        e.data = payload + offset;
        e.name = utf16 ? Utf8(r.wstring_at(nameAt)) : r.cstring_at(nameAt);
        if (!r.ok()) return Fail(why, "BND4: an entry name runs past the end");
        out.push_back(std::move(e));
    }
    return true;
}

}  // namespace

bool ReadBnd(const uint8_t* data, size_t size, std::vector<BndEntry>& out, std::string* why) {
    if (size >= 4 && memcmp(data, "BND3", 4) == 0) return Read3(data, size, data, size, out, why);
    if (size >= 4 && memcmp(data, "BND4", 4) == 0) return Read4(data, size, data, size, out, why);
    return Fail(why, "not a BND3 or BND4 archive");
}

bool ReadBhf(const uint8_t* header, size_t headerSize, const uint8_t* payload,
             size_t payloadSize, std::vector<BndEntry>& out, std::string* why) {
    if (headerSize >= 4 && memcmp(header, "BHF3", 4) == 0)
        return Read3(header, headerSize, payload, payloadSize, out, why);
    if (headerSize >= 4 && memcmp(header, "BHF4", 4) == 0)
        return Read4(header, headerSize, payload, payloadSize, out, why);
    return Fail(why, "not a BHF3 or BHF4 index");
}

const BndEntry* FindEntry(const std::vector<BndEntry>& entries, const std::string& suffix) {
    for (const BndEntry& e : entries) {
        if (e.name.size() < suffix.size()) continue;
        const size_t at = e.name.size() - suffix.size();
        bool same = true;
        for (size_t i = 0; i < suffix.size() && same; ++i) {
            char a = e.name[at + i], b = suffix[i];
            if (a == '\\') a = '/';
            if (b == '\\') b = '/';
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            same = a == b;
        }
        // The match must start at a path boundary: "c0000.tae" must not
        // find "xc0000.tae".
        if (same && (at == 0 || e.name[at - 1] == '\\' || e.name[at - 1] == '/' ||
                     suffix[0] == '/' || suffix[0] == '\\'))
            return &e;
    }
    return nullptr;
}

Bytes WriteBnd4Short(const std::vector<BndEntry>& entries, const char version[8], size_t alignment) {
    const size_t header = 0x40, entrySize = 0x18, count = entries.size();
    const size_t namesAt = header + count * entrySize;
    std::vector<size_t> nameAt;
    Bytes names;
    for (const auto& e : entries) {
        nameAt.push_back(namesAt + names.size());
        names.insert(names.end(), e.name.begin(), e.name.end());
        names.push_back(0);
    }
    const size_t namesEnd = namesAt + names.size();
    Bytes out(namesEnd, 0);
    std::vector<size_t> dataAt;
    for (size_t i = 0; i < count; ++i) {
        while (out.size() % alignment) out.push_back(0);  // every payload starts aligned
        dataAt.push_back(out.size());
        out.insert(out.end(), entries[i].data, entries[i].data + entries[i].size);
    }
    auto put32 = [&](size_t at, uint32_t v) { for (int k = 0; k < 4; ++k) out[at + k] = (uint8_t)(v >> (8 * k)); };
    auto put64 = [&](size_t at, uint64_t v) { for (int k = 0; k < 8; ++k) out[at + k] = (uint8_t)(v >> (8 * k)); };
    memcpy(out.data(), "BND4", 4);
    out[0x0A] = 1;  // a flag Dark Souls II writes there, measured
    put32(0x0C, (uint32_t)count);
    put64(0x10, header);
    memcpy(out.data() + 0x18, version, 8);
    put64(0x20, entrySize);
    put64(0x28, namesEnd);
    out[0x31] = 0x30;
    for (size_t i = 0; i < count; ++i) {
        const size_t rec = header + i * entrySize;
        put32(rec, 0x40);
        put32(rec + 4, 0xFFFFFFFFu);
        put64(rec + 8, entries[i].size);
        put32(rec + 0x10, (uint32_t)dataAt[i]);
        put32(rec + 0x14, (uint32_t)nameAt[i]);
    }
    memcpy(out.data() + namesAt, names.data(), names.size());
    return out;
}

}  // namespace souls
