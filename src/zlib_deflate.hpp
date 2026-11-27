#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rc2pdf {

namespace detail {

inline uint32_t adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    constexpr uint32_t MOD = 65521;
    size_t i = 0;
    while (i < len) {
        size_t chunk = std::min<size_t>(len - i, 5552);
        for (size_t j = 0; j < chunk; ++j) {
            s1 += data[i + j];
            s2 += s1;
        }
        s1 %= MOD;
        s2 %= MOD;
        i += chunk;
    }
    return (s2 << 16) | s1;
}

class BitWriter {
public:
    explicit BitWriter(std::vector<uint8_t>& out) : out_(out) {}

    void writeBits(uint32_t value, int count) {
        bitBuf_ |= (static_cast<uint64_t>(value) & ((1ULL << count) - 1ULL)) << bitCount_;
        bitCount_ += count;
        while (bitCount_ >= 8) {
            out_.push_back(static_cast<uint8_t>(bitBuf_ & 0xFF));
            bitBuf_ >>= 8;
            bitCount_ -= 8;
        }
    }

    void writeBitsReversed(uint32_t code, int count) {
        uint32_t rev = 0;
        for (int i = 0; i < count; ++i) {
            rev = (rev << 1) | ((code >> i) & 1U);
        }
        writeBits(rev, count);
    }

    void flushByte() {
        if (bitCount_ > 0) {
            out_.push_back(static_cast<uint8_t>(bitBuf_ & 0xFF));
            bitBuf_ = 0;
            bitCount_ = 0;
        }
    }

private:
    std::vector<uint8_t>& out_;
    uint64_t bitBuf_ = 0;
    int bitCount_ = 0;
};

inline void writeFixedLiteral(BitWriter& bw, uint32_t sym) {
    if (sym <= 143) {
        bw.writeBitsReversed(0x30U + sym, 8);
    } else if (sym <= 255) {
        bw.writeBitsReversed(0x190U + (sym - 144U), 9);
    } else if (sym <= 279) {
        bw.writeBitsReversed(sym - 256U, 7);
    } else {
        bw.writeBitsReversed(0xC0U + (sym - 280U), 8);
    }
}

inline void writeFixedMatch(BitWriter& bw, uint32_t length, uint32_t distance) {
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10,
        11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115,
        131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0,
        1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4,
        5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13,
        17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073,
        4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2,
        3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10,
        11, 11, 12, 12, 13, 13
    };

    int li = 28;
    if (length < 258) {
        li = 0;
        while (li < 27 && length >= kLenBase[li + 1]) {
            ++li;
        }
    }
    writeFixedLiteral(bw, 257U + static_cast<uint32_t>(li));
    if (kLenExtra[li] > 0) {
        bw.writeBits(length - kLenBase[li], kLenExtra[li]);
    }

    int di = 0;
    while (di < 29 && distance >= kDistBase[di + 1]) {
        ++di;
    }
    bw.writeBitsReversed(static_cast<uint32_t>(di), 5);
    if (kDistExtra[di] > 0) {
        bw.writeBits(distance - kDistBase[di], kDistExtra[di]);
    }
}

inline uint32_t hash3(const uint8_t* p) {
    uint32_t v = (static_cast<uint32_t>(p[0]) << 16) |
                 (static_cast<uint32_t>(p[1]) << 8) |
                 static_cast<uint32_t>(p[2]);
    return ((v * 0x1E35A7BDu) >> 17) & 0x7FFFu;
}

} // namespace detail

// Compresses raw bytes into an RFC 1950 zlib stream compatible with PDF /FlateDecode.
inline std::vector<uint8_t> zlibCompress(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(len / 2 + 64);

    // Zlib header: CM=8, CINFO=7 (32K window), FLEVEL=2, valid FCHECK
    out.push_back(0x78);
    out.push_back(0x9C);

    std::vector<uint8_t> deflated;
    deflated.reserve(len / 2 + 32);

    if (len == 0) {
        detail::BitWriter bw(deflated);
        bw.writeBits(1, 1); // BFINAL = 1
        bw.writeBits(1, 2); // BTYPE = 01 (Fixed Huffman)
        detail::writeFixedLiteral(bw, 256);
        bw.flushByte();
    } else {
        detail::BitWriter bw(deflated);
        bw.writeBits(1, 1); // BFINAL = 1
        bw.writeBits(1, 2); // BTYPE = 01 (Fixed Huffman)

        constexpr size_t kWindow = 32768;
        constexpr size_t kMinMatch = 3;
        constexpr size_t kMaxMatch = 258;
        constexpr int kMaxChain = 24;

        std::vector<int32_t> head(32768, -1);
        std::vector<int32_t> prev(kWindow, -1);

        auto insertHash = [&](size_t pos) {
            if (pos + kMinMatch <= len) {
                uint32_t h = detail::hash3(data + pos);
                prev[pos & (kWindow - 1)] = head[h];
                head[h] = static_cast<int32_t>(pos);
            }
        };

        auto findBestMatch = [&](size_t pos, size_t& bestLen, size_t& bestDist) {
            bestLen = 0;
            bestDist = 0;
            if (pos + kMinMatch > len) return;

            uint32_t h = detail::hash3(data + pos);
            int32_t cand = head[h];
            size_t maxLen = std::min<size_t>(kMaxMatch, len - pos);
            int steps = 0;

            while (cand >= 0 && steps < kMaxChain) {
                size_t cpos = static_cast<size_t>(cand);
                if (pos - cpos > kWindow) break;
                size_t dist = pos - cpos;
                if (dist >= 1) {
                    if (bestLen < kMinMatch ||
                        (data[cpos + bestLen] == data[pos + bestLen] && data[cpos] == data[pos])) {
                        size_t m = 0;
                        while (m < maxLen && data[cpos + m] == data[pos + m]) {
                            ++m;
                        }
                        if (m >= kMinMatch && m > bestLen) {
                            bestLen = m;
                            bestDist = dist;
                            if (bestLen == maxLen) break;
                        }
                    }
                }
                cand = prev[cpos & (kWindow - 1)];
                ++steps;
            }
        };

        size_t pos = 0;
        while (pos < len) {
            size_t matchLen = 0;
            size_t matchDist = 0;
            findBestMatch(pos, matchLen, matchDist);

            if (matchLen >= kMinMatch) {
                // Simple 1-step lazy match for noticeably tighter compression on pixel streams
                if (matchLen < 32 && pos + 1 + kMinMatch <= len) {
                    insertHash(pos);
                    size_t nextLen = 0;
                    size_t nextDist = 0;
                    findBestMatch(pos + 1, nextLen, nextDist);
                    if (nextLen > matchLen + 1) {
                        detail::writeFixedLiteral(bw, data[pos]);
                        ++pos;
                        continue;
                    }
                    // Continue with original match; pos hash already inserted
                    detail::writeFixedMatch(bw, static_cast<uint32_t>(matchLen), static_cast<uint32_t>(matchDist));
                    for (size_t k = 1; k < matchLen; ++k) {
                        insertHash(pos + k);
                    }
                    pos += matchLen;
                } else {
                    detail::writeFixedMatch(bw, static_cast<uint32_t>(matchLen), static_cast<uint32_t>(matchDist));
                    for (size_t k = 0; k < matchLen; ++k) {
                        insertHash(pos + k);
                    }
                    pos += matchLen;
                }
            } else {
                insertHash(pos);
                detail::writeFixedLiteral(bw, data[pos]);
                ++pos;
            }
        }

        detail::writeFixedLiteral(bw, 256);
        bw.flushByte();
    }

    // Stored-block fallback if data is incompressible (prevents expansion)
    size_t storedSize = 0;
    if (len > 0) {
        size_t numBlocks = (len + 65534) / 65535;
        storedSize = len + numBlocks * 5;
    }

    if (len > 0 && deflated.size() > storedSize) {
        size_t offset = 0;
        while (offset < len) {
            size_t chunk = std::min<size_t>(len - offset, 65535);
            uint8_t bfinal = (offset + chunk == len) ? 1 : 0;
            out.push_back(bfinal); // BTYPE = 00
            uint16_t l16 = static_cast<uint16_t>(chunk);
            uint16_t nl16 = static_cast<uint16_t>(~l16);
            out.push_back(static_cast<uint8_t>(l16 & 0xFF));
            out.push_back(static_cast<uint8_t>((l16 >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(nl16 & 0xFF));
            out.push_back(static_cast<uint8_t>((nl16 >> 8) & 0xFF));
            out.insert(out.end(), data + offset, data + offset + chunk);
            offset += chunk;
        }
    } else {
        out.insert(out.end(), deflated.begin(), deflated.end());
    }

    uint32_t adler = detail::adler32(data, len);
    out.push_back(static_cast<uint8_t>((adler >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((adler >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((adler >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(adler & 0xFF));

    return out;
}

} // namespace rc2pdf
