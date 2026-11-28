// zlib stream decoder (RFC 1950 wrapper around RFC 1951 DEFLATE), own implementation (MIT).
//
// Used by XCRDAPI when no zlib1.dll is available (request.cpp): the title's DirectStorage reads
// from shaders.rpf are zlib streams (header 78 da, measured 2026-11-28: five reads of the boot,
// each 64 KiB once inflated, identical to Python's zlib). Pure and freestanding (<stddef.h>,
// <stdint.h>): no allocation, tables on the stack; unit-tested natively (tests/test_inflate.cpp).
//
// Decoding is canonical-Huffman, bit by bit (simple and verifiable; not the fastest: a table
// decoder can replace it once storage throughput is measured). Rejects: bad header, preset
// dictionary, reserved block type, stored-length mismatch, over-subscribed or invalid code
// lengths, invalid length/distance symbols, distances before the start of the output, output
// beyond `capacity`, truncated input, Adler-32 mismatch.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace ds::zinflate {

enum class Status { ok, bad_header, bad_data, truncated, output_full, bad_checksum };

struct Result {
    Status status;
    size_t produced; // bytes written to `out`
    size_t consumed; // bytes of `in` used, trailer included (valid when status == ok)
};

namespace detail {

struct Bits {
    const uint8_t* in;
    size_t size, at;
    uint64_t buffer;
    unsigned count;
    bool eof;

    // Next `n` (0..24) bits, least significant first; sets eof past the end.
    uint32_t get(unsigned n) {
        while (count < n) {
            if (at == size) {
                eof = true;
                return 0;
            }
            buffer |= uint64_t{in[at++]} << count;
            count += 8;
        }
        const uint32_t v = static_cast<uint32_t>(buffer & ((uint64_t{1} << n) - 1));
        buffer >>= n;
        count -= n;
        return v;
    }
    void align() { // drop to a byte boundary
        const unsigned drop = count % 8;
        buffer >>= drop;
        count -= drop;
    }
};

constexpr unsigned kMaxBits = 15;

struct Huffman {
    uint16_t count[kMaxBits + 1]; // codes per length
    uint16_t symbol[320];         // symbols ordered by code
};

// Builds from code lengths; false when over-subscribed. Incomplete codes are accepted (a single
// distance code is legal; decoding an unused code then fails).
inline bool build(Huffman& h, const uint8_t* lengths, unsigned n) {
    for (unsigned i = 0; i <= kMaxBits; ++i)
        h.count[i] = 0;
    for (unsigned s = 0; s < n; ++s)
        ++h.count[lengths[s]];
    int left = 1;
    for (unsigned len = 1; len <= kMaxBits; ++len) {
        left = 2 * left - h.count[len];
        if (left < 0)
            return false;
    }
    uint16_t offset[kMaxBits + 2];
    offset[1] = 0;
    for (unsigned len = 1; len < kMaxBits; ++len)
        offset[len + 1] = static_cast<uint16_t>(offset[len] + h.count[len]);
    for (unsigned s = 0; s < n; ++s)
        if (lengths[s] != 0)
            h.symbol[offset[lengths[s]]++] = static_cast<uint16_t>(s);
    return true;
}

// Next symbol, or -1 (invalid code or end of input).
inline int decode(Bits& b, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (unsigned len = 1; len <= kMaxBits; ++len) {
        code |= static_cast<int>(b.get(1));
        if (b.eof)
            return -1;
        const int count = h.count[len];
        if (code - first < count)
            return h.symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

constexpr uint16_t kLengthBase[29] = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                      15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                      67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                    33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// Decodes one Huffman-coded block body.
inline Status codes(Bits& b, const Huffman& lit, const Huffman& dist, uint8_t* out, size_t cap,
                    size_t& n) {
    for (;;) {
        const int s = decode(b, lit);
        if (s < 0)
            return b.eof ? Status::truncated : Status::bad_data;
        if (s < 256) {
            if (n == cap)
                return Status::output_full;
            out[n++] = static_cast<uint8_t>(s);
            continue;
        }
        if (s == 256)
            return Status::ok;
        const int li = s - 257;
        if (li >= 29)
            return Status::bad_data;
        const size_t len = kLengthBase[li] + b.get(kLengthExtra[li]);
        const int ds = decode(b, dist);
        if (ds < 0)
            return b.eof ? Status::truncated : Status::bad_data;
        if (ds >= 30)
            return Status::bad_data;
        const size_t d = kDistBase[ds] + b.get(kDistExtra[ds]);
        if (b.eof)
            return Status::truncated;
        if (d > n)
            return Status::bad_data;
        if (len > cap - n)
            return Status::output_full;
        for (size_t i = 0; i < len; ++i, ++n) // byte by byte: overlapping copies repeat
            out[n] = out[n - d];
    }
}

inline Status fixed(Bits& b, uint8_t* out, size_t cap, size_t& n) {
    Huffman lit, dist;
    uint8_t lengths[288];
    unsigned s = 0;
    for (; s < 144; ++s)
        lengths[s] = 8;
    for (; s < 256; ++s)
        lengths[s] = 9;
    for (; s < 280; ++s)
        lengths[s] = 7;
    for (; s < 288; ++s)
        lengths[s] = 8;
    build(lit, lengths, 288);
    for (s = 0; s < 30; ++s)
        lengths[s] = 5;
    build(dist, lengths, 30);
    return codes(b, lit, dist, out, cap, n);
}

inline Status dynamic(Bits& b, uint8_t* out, size_t cap, size_t& n) {
    const unsigned nlen = b.get(5) + 257, ndist = b.get(5) + 1, ncode = b.get(4) + 4;
    if (b.eof)
        return Status::truncated;
    if (nlen > 286 || ndist > 30)
        return Status::bad_data;
    static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                           11, 4,  12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[320] = {};
    for (unsigned i = 0; i < ncode; ++i)
        lengths[kOrder[i]] = static_cast<uint8_t>(b.get(3));
    if (b.eof)
        return Status::truncated;
    Huffman lencode;
    if (!build(lencode, lengths, 19))
        return Status::bad_data;
    for (unsigned i = 0; i < 19; ++i)
        lengths[i] = 0;
    for (unsigned i = 0; i < nlen + ndist;) {
        const int s = decode(b, lencode);
        if (s < 0)
            return b.eof ? Status::truncated : Status::bad_data;
        if (s < 16) {
            lengths[i++] = static_cast<uint8_t>(s);
            continue;
        }
        uint8_t value = 0;
        unsigned repeat;
        if (s == 16) {
            if (i == 0)
                return Status::bad_data; // nothing to repeat
            value = lengths[i - 1];
            repeat = 3 + b.get(2);
        } else if (s == 17) {
            repeat = 3 + b.get(3);
        } else {
            repeat = 11 + b.get(7);
        }
        if (b.eof)
            return Status::truncated;
        if (i + repeat > nlen + ndist)
            return Status::bad_data;
        while (repeat-- != 0)
            lengths[i++] = value;
    }
    if (lengths[256] == 0)
        return Status::bad_data; // no end-of-block code
    Huffman lit, dist;
    if (!build(lit, lengths, nlen) || !build(dist, lengths + nlen, ndist))
        return Status::bad_data;
    return codes(b, lit, dist, out, cap, n);
}

} // namespace detail

// Decodes the zlib stream in [in, in + size) into `out` (at most `capacity` bytes).
inline Result zlib_decompress(const uint8_t* in, size_t size, uint8_t* out, size_t capacity) {
    using namespace detail;
    Result r{Status::ok, 0, 0};
    if (size < 6)
        return {Status::truncated, 0, 0};
    const unsigned cmf = in[0], flg = in[1];
    if ((cmf & 0x0f) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20) != 0)
        return {Status::bad_header, 0, 0};
    Bits b{in + 2, size - 2, 0, 0, 0, false};
    size_t& n = r.produced;
    for (bool last = false; !last;) {
        last = b.get(1) != 0;
        const uint32_t type = b.get(2);
        if (b.eof)
            return {Status::truncated, n, 0};
        Status s;
        if (type == 0) {
            b.align();
            const uint32_t len = b.get(16), nlen = b.get(16);
            if (b.eof)
                return {Status::truncated, n, 0};
            if (len != (~nlen & 0xffff))
                return {Status::bad_data, n, 0};
            // The bit buffer holds whole bytes here; take them first, then copy directly.
            uint32_t left = len;
            while (left != 0 && b.count != 0) {
                if (n == capacity)
                    return {Status::output_full, n, 0};
                out[n++] = static_cast<uint8_t>(b.get(8));
                --left;
            }
            if (left > b.size - b.at)
                return {Status::truncated, n, 0};
            if (left > capacity - n)
                return {Status::output_full, n, 0};
            for (uint32_t i = 0; i < left; ++i)
                out[n++] = b.in[b.at++];
            s = Status::ok;
        } else if (type == 1) {
            s = fixed(b, out, capacity, n);
        } else if (type == 2) {
            s = dynamic(b, out, capacity, n);
        } else {
            s = Status::bad_data;
        }
        if (s != Status::ok)
            return {s, n, 0};
    }
    b.align();
    const size_t trailer = b.at - b.count / 8; // first byte not consumed by the deflate stream
    if (b.size - trailer < 4)
        return {Status::truncated, n, 0};
    const uint8_t* t = b.in + trailer;
    const uint32_t expect =
        (uint32_t{t[0]} << 24) | (uint32_t{t[1]} << 16) | (uint32_t{t[2]} << 8) | t[3];
    uint32_t a = 1, c = 0;
    for (size_t i = 0; i < n; ++i) { // Adler-32
        a = (a + out[i]) % 65521;
        c = (c + a) % 65521;
    }
    if (((c << 16) | a) != expect)
        return {Status::bad_checksum, n, 0};
    r.consumed = 2 + trailer + 4;
    return r;
}

} // namespace ds::zinflate
