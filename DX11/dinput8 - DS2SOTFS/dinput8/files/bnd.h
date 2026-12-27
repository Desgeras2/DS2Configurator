// bnd.h - the archives every guest game packs its files into: BND3 and BND4,
// and their split forms BHF3/BHF4 (an index, with the data in a .bdt beside it).
//
// Measured, and what this reader therefore trusts:
//
//   BND3 (Demon's Souls, Dark Souls 1): byte 0x0D is the big-endian flag,
//     byte 0x0E says the format byte at 0x0C is stored bit-reversed (Demon's
//     Souls writes 0x2E for 0x74). Format bit 0x04 adds a sixth entry field
//     repeating the size. Entries start at 0x20: flags, size, offset, id,
//     name offset (+ size again). Names are Shift-JIS or ASCII.
//     Measured on Dark Souls Remastered's chr folder, its navmesh archives, and
//     Demon's Souls' message archives. tools/souls.py is the reference.
//     Formats accepted: 0x70, 0x74, 0x54. Every archive of Demon's Souls
//     (3,601) and Dark Souls Remastered (2,674) reads.
//
//   BND4 (Dark Souls II, Bloodborne): byte 0x09 is the big-endian flag (0 in
//     every file measured), byte 0x30 says names are UTF-16, the u64 at 0x20 is
//     the entry size. A 0x24-byte entry is flags, -1, u64 size, u64
//     uncompressed size, u32 offset, i32 id, u32 name offset; the short
//     0x18-byte entry (Dark Souls II's regulation) drops the uncompressed size
//     and the id. Bloodborne, 250 archives sampled: all little-endian, UTF-16,
//     format 0x74, 0x24-byte entries.
//
// Anything outside what was measured is REFUSED with a reason, never guessed.
#pragma once

#include <string>
#include <vector>

#include "bytes.h"

namespace souls {

struct BndEntry {
    int32_t id = -1;
    // The name as UTF-8 when the archive stores UTF-16, otherwise the bytes as
    // stored (Shift-JIS or ASCII). Guest paths are ASCII in practice; the
    // Japanese ones are compared, never displayed.
    std::string name;
    const uint8_t* data = nullptr;  // points into the archive (or its .bdt)
    size_t size = 0;
};

// Reads a BND3 or BND4 archive. `data` must outlive the entries.
bool ReadBnd(const uint8_t* data, size_t size, std::vector<BndEntry>& out,
             std::string* why = nullptr);

// Reads a split archive: a BHF3/BHF4 index and the .bdt holding the data.
bool ReadBhf(const uint8_t* header, size_t headerSize, const uint8_t* payload,
             size_t payloadSize, std::vector<BndEntry>& out, std::string* why = nullptr);

// The entry whose name ends with `suffix` (case-insensitive, either slash), or
// nullptr. Guest archives store full source-tree paths; callers ask by the
// file's own name.
const BndEntry* FindEntry(const std::vector<BndEntry>& entries, const std::string& suffix);

// Writes a BND4 with the SHORT 0x18-byte entry - the layout of Dark Souls II's
// regulation (tools/souls.py write_bnd4_short): format byte 0x30, ASCII names
// straight after the entry table (+0x28 holds their end), payloads from the
// next 16-byte boundary, each aligned the same way, the last one not padded.
// WriteBnd4Short(ReadBnd(the regulation)) is the regulation, byte for byte
// (`layer_test regulation`).
Bytes WriteBnd4Short(const std::vector<BndEntry>& entries, const char version[8] = "02000200",
                     size_t alignment = 16);

}  // namespace souls
