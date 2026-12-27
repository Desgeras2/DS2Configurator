// dcx.h - the compressed containers every guest game wraps its files in.
//
// Three forms, measured 2026-09-23 over every compressed file of the three
// priority games, all fields big-endian in all of them:
//
//   DCX + DFLT   Dark Souls Remastered (4,576 files), Bloodborne
//       0x00 "DCX\0"  0x04 version  0x08 DCS offset  0x0C DCP offset
//       DCS: "DCS\0" u32 uncompressed size, u32 compressed size
//       DCP: "DCP\0" method, u32 DCP block size -> the DCA follows it
//       DCA: "DCA\0" u32 DCA block size -> the data follows it (a zlib stream)
//     The two header words at 0x10 and 0x14 are NOT offsets one can trust:
//     Bloodborne writes them absolute and the other two games relative, so the
//     chain is followed through the block sizes instead.
//
//   DCX + EDGE   Demon's Souls (3,369 files): the same chain, and the DCA
//     block holds an "EgdT" table: u32 0x00010100, u32 header size 0x24, u32
//     entry size 0x10, u32 block size 0x10000, u32 the last block's size, u32
//     where the blocks start (from the table), u32 block count, u32; then per
//     block u64 offset (from where the blocks start), u32 stored size, u32 1
//     when the block is raw DEFLATE or 0 when it is stored as is.
//
//   DCP + DFLT   Demon's Souls (235 files), the older form with no DCX header:
//       0x00 "DCP\0" "DFLT" u32 DCP block size -> DCS: u32 uncompressed,
//       u32 compressed, then a zlib stream.
#pragma once

#include <string>

#include "bytes.h"

namespace souls {

enum class Packing { None, DcxDeflate, DcxEdge, DcpDeflate };

// True when the bytes are one of the three compressed forms.
bool IsCompressed(const uint8_t* data, size_t size);

// Decompresses a DCX or DCP file into `out` (replacing its contents). A file
// that is not compressed is copied through unchanged, with Packing::None.
// On failure returns false and says why in `*why` when given.
bool Decompress(const uint8_t* data, size_t size, Bytes& out,
                Packing* packing = nullptr, std::string* why = nullptr);

}  // namespace souls
