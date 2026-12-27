// inflate.h - the DEFLATE decoder every guest game's compression rests on.
//
// Measured 2026-09-23 over every compressed file of three games, with zero
// failures: Dark Souls Remastered (4,576 files) and Bloodborne use DCX "DFLT",
// a zlib stream; Demon's Souls uses DCX "EDGE" (3,369 files), 64 KB blocks each
// raw DEFLATE, and the older DCP "DFLT" (235 files), a zlib stream. All of it is
// DEFLATE (RFC 1951), so this one decoder serves them all. Written here from the
// RFC; no zlib.
#pragma once

#include <cstddef>
#include <cstdint>

#include "bytes.h"

namespace souls {

// Decodes a raw DEFLATE stream (RFC 1951) and appends to `out`. `limit` is
// the most bytes the stream may produce; a stream that would exceed it fails.
// Returns false on any malformed or truncated input. On success `*used`, when
// given, receives the number of input bytes the stream occupied.
bool Inflate(const uint8_t* in, size_t size, Bytes& out, size_t limit,
             size_t* used = nullptr);

// Decodes a zlib stream (RFC 1950): the two-byte header, the DEFLATE data and
// the Adler-32 of the output, which is checked. `expected` is the output size
// the container states; a stream producing anything else fails.
bool InflateZlib(const uint8_t* in, size_t size, Bytes& out, size_t expected);

// Adler-32 (RFC 1950) of a buffer.
uint32_t Adler32(const uint8_t* data, size_t size);

}  // namespace souls
