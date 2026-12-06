#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace drop {

namespace detail {
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCnt = 0;

    bool EnsureBits(int n) {
        while (bitCnt < n) {
            if (bytePos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCnt;
            bitCnt += 8;
        }
        return true;
    }

    bool ReadBits(int n, uint32_t& out) {
        if (!EnsureBits(n)) return false;
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCnt -= n;
        return true;
    }

    void AlignByte() {
        int dropBits = bitCnt & 7;
        bitBuf >>= dropBits;
        bitCnt -= dropBits;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    int counts[kMaxBits + 1]{};
    std::vector<int> symbols;

    bool Build(const int* lengths, int numSyms) {
        std::memset(counts, 0, sizeof(counts));
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
            counts[lengths[i]]++;
        }
        if (counts[0] == numSyms) {
            symbols.clear();
            return true;
        }
        int offsets[kMaxBits + 1]{};
        int sum = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offsets[len] = sum;
            sum += counts[len];
        }
        symbols.assign(sum, 0);
        for (int sym = 0; sym < numSyms; ++sym) {
            int len = lengths[sym];
            if (len != 0) symbols[offsets[len]++] = sym;
        }
        return true;
    }

    bool Decode(BitReader& br, int& outSym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int count = counts[len];
            if (code - count < first) {
                int idx = index + (code - first);
                if (idx < 0 || idx >= static_cast<int>(symbols.size())) return false;
                outSym = symbols[idx];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};
} // namespace detail

inline bool InflateRawDeflate(const uint8_t* src, size_t srcLen, std::string& out) {
    out.clear();
    if (!src || srcLen == 0) return false;

    static const int kLenBase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const int kLenExtra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const int kDistBase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const int kDistExtra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    static const int kClOrder[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

    detail::BitReader br{ src, srcLen, 0, 0, 0 };
    uint32_t bfinal = 0;

    do {
        uint32_t btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) return false;

        if (btype == 0) {
            br.AlignByte();
            uint32_t len = 0, nlen = 0;
            if (!br.ReadBits(16, len) || !br.ReadBits(16, nlen)) return false;
            if ((len ^ 0xFFFFu) != nlen) return false;
            for (uint32_t i = 0; i < len; ++i) {
                uint32_t ch = 0;
                if (!br.ReadBits(8, ch)) return false;
                out.push_back(static_cast<char>(ch));
            }
            continue;
        }

        if (btype == 3) return false;

        detail::HuffTable litTable, distTable;
        if (btype == 1) {
            int litLens[288]{};
            for (int i = 0; i <= 143; ++i) litLens[i] = 8;
            for (int i = 144; i <= 255; ++i) litLens[i] = 9;
            for (int i = 256; i <= 279; ++i) litLens[i] = 7;
            for (int i = 280; i <= 287; ++i) litLens[i] = 8;
            int distLens[32]{};
            for (int i = 0; i < 32; ++i) distLens[i] = 5;
            if (!litTable.Build(litLens, 288) || !distTable.Build(distLens, 32)) return false;
        } else {
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            if (!br.ReadBits(5, hlit) || !br.ReadBits(5, hdist) || !br.ReadBits(4, hclen)) return false;
            int nLit = static_cast<int>(hlit) + 257;
            int nDist = static_cast<int>(hdist) + 1;
            int nCl = static_cast<int>(hclen) + 4;
            if (nLit > 286 || nDist > 30) return false;

            int clLens[19]{};
            for (int i = 0; i < nCl; ++i) {
                uint32_t v = 0;
                if (!br.ReadBits(3, v)) return false;
                clLens[kClOrder[i]] = static_cast<int>(v);
            }
            detail::HuffTable clTable;
            if (!clTable.Build(clLens, 19)) return false;

            std::vector<int> allLens(nLit + nDist, 0);
            int idx = 0;
            while (idx < nLit + nDist) {
                int sym = 0;
                if (!clTable.Decode(br, sym)) return false;
                if (sym < 16) {
                    allLens[idx++] = sym;
                } else {
                    int rep = 0;
                    int val = 0;
                    uint32_t extra = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.ReadBits(2, extra)) return false;
                        val = allLens[idx - 1];
                        rep = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.ReadBits(3, extra)) return false;
                        rep = 3 + static_cast<int>(extra);
                    } else {
                        if (!br.ReadBits(7, extra)) return false;
                        rep = 11 + static_cast<int>(extra);
                    }
                    if (idx + rep > nLit + nDist) return false;
                    for (int k = 0; k < rep; ++k) allLens[idx++] = val;
                }
            }
            if (!litTable.Build(allLens.data(), nLit) ||
                !distTable.Build(allLens.data() + nLit, nDist)) return false;
        }

        while (true) {
            int sym = 0;
            if (!litTable.Decode(br, sym)) return false;
            if (sym < 256) {
                out.push_back(static_cast<char>(sym));
            } else if (sym == 256) {
                break;
            } else {
                int lenIdx = sym - 257;
                if (lenIdx < 0 || lenIdx >= 29) return false;
                uint32_t extraLen = 0;
                if (kLenExtra[lenIdx] > 0 && !br.ReadBits(kLenExtra[lenIdx], extraLen)) return false;
                size_t matchLen = static_cast<size_t>(kLenBase[lenIdx] + static_cast<int>(extraLen));

                int distSym = 0;
                if (!distTable.Decode(br, distSym) || distSym < 0 || distSym >= 30) return false;
                uint32_t extraDist = 0;
                if (kDistExtra[distSym] > 0 && !br.ReadBits(kDistExtra[distSym], extraDist)) return false;
                size_t dist = static_cast<size_t>(kDistBase[distSym] + static_cast<int>(extraDist));
                if (dist == 0 || dist > out.size()) return false;

                for (size_t k = 0; k < matchLen; ++k) {
                    char ch = out[out.size() - dist];
                    out.push_back(ch);
                }
            }
        }
    } while (!bfinal);

    return true;
}

inline bool GunzipToString(const std::string& raw, std::string& out) {
    if (raw.size() < 18 || static_cast<uint8_t>(raw[0]) != 0x1F || static_cast<uint8_t>(raw[1]) != 0x8B) {
        out = raw;
        return true;
    }
    if (static_cast<uint8_t>(raw[2]) != 8) return false;
    uint8_t flg = static_cast<uint8_t>(raw[3]);
    size_t pos = 10;
    if (flg & 0x04) {
        if (pos + 2 > raw.size()) return false;
        uint16_t xlen = static_cast<uint8_t>(raw[pos]) | (static_cast<uint8_t>(raw[pos + 1]) << 8);
        pos += 2 + xlen;
    }
    auto skipZ = [&]() -> bool {
        while (pos < raw.size() && raw[pos] != '\0') ++pos;
        if (pos >= raw.size()) return false;
        ++pos;
        return true;
    };
    if ((flg & 0x08) && !skipZ()) return false;
    if ((flg & 0x10) && !skipZ()) return false;
    if (flg & 0x02) pos += 2;
    if (pos + 8 > raw.size()) return false;

    const uint8_t* deflateStart = reinterpret_cast<const uint8_t*>(raw.data() + pos);
    size_t deflateLen = raw.size() - pos - 8;
    return InflateRawDeflate(deflateStart, deflateLen, out);
}

} // namespace drop
