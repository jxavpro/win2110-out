#pragma once

#include <cstdint>
#include <algorithm>
#include <vector>
#include <thread>

namespace win2110 {
namespace ip10 {

// Exact constants from Blackmagic IP10 v1.1 specification (June 2024), 10:8 mode:
//   SetupBMIP10(&cfg, 10, 8)
constexpr int kSampleStates       = 1024; // 1 << 10
constexpr int kCodedStates        = 256;  // 1 << 8
constexpr int kLossyCodeWidth     = 7;    // (1 << (10 - 8 + 1)) - 1
constexpr int kLossyRounding      = 3;    // 7 / 2
constexpr int kLosslessCodes      = 128;  // 256 / 2
constexpr int kLossyCodes         = 128;  // 256 / 2
constexpr int kCodeTables         = 129;  // 1 + 128 (tables 0..128)
constexpr int kDefaultTable       = 64;   // 129 / 2 (matches prev sample 0x200 = 512)
constexpr int kLowestTableThresh  = 64;   // 128 / 2
constexpr int kHighestTableThresh = 960;  // 1024 - 64
constexpr int kLossyFlag          = 128;  // 0x80

inline int next_table(int sample) {
    if (sample < kLowestTableThresh) return 0;
    if (sample >= kHighestTableThresh) return kLossyCodes;
    return (sample - kLowestTableThresh + kLossyRounding) / kLossyCodeWidth;
}

inline int decode_sample(int table, uint8_t code_word) {
    int idx = code_word & ~kLossyFlag;
    if (code_word & kLossyFlag) {
        if (idx < table)
            return idx * kLossyCodeWidth + kLossyRounding;
        return idx * kLossyCodeWidth + kLossyRounding + kLosslessCodes;
    }
    return table * kLossyCodeWidth + idx;
}

inline uint8_t encode_sample(int table, int sample, int& decoded_out) {
    sample = std::clamp(sample, 0, kSampleStates - 1);
    int lossless_low = table * kLossyCodeWidth;
    int lossless_high = lossless_low + kLosslessCodes;
    uint8_t cw;
    if (sample >= lossless_low && sample < lossless_high) {
        cw = static_cast<uint8_t>(sample - lossless_low);
    } else if (sample < lossless_low) {
        cw = static_cast<uint8_t>(kLossyFlag | (sample / kLossyCodeWidth));
    } else {
        cw = static_cast<uint8_t>(kLossyFlag | ((sample - lossless_high) / kLossyCodeWidth + table));
    }
    decoded_out = decode_sample(table, cw);
    return cw;
}

// Encodes BGRA frame to Blackmagic IP10 10:8 wire format:
//   - Row-synchronized: Y0, Y1, Cb, Cr context tables reset to 64 (0x200) at start of every row
//   - Wire layout matches ST 2110-20 8-bit UYVY: [Cb, Y0, Cr, Y1] (4 bytes per 2 pixels)
inline void encode_bgra_to_ip10(const uint8_t* bgra,
                                int src_stride,
                                uint32_t width,
                                uint32_t height,
                                bool bt601,
                                uint8_t* dst) {
    auto slice = [&](uint32_t y_start, uint32_t y_end) {
        for (uint32_t y = y_start; y < y_end; ++y) {
            const uint8_t* row = bgra + static_cast<size_t>(y) * src_stride;
            uint8_t* out = dst + static_cast<size_t>(y) * (width * 2);

            // Reset all 4 independent 4:2:2 context tables at start of row (prev sample = 0x200)
            int tbl_cb = kDefaultTable;
            int tbl_y0 = kDefaultTable;
            int tbl_cr = kDefaultTable;
            int tbl_y1 = kDefaultTable;

            for (uint32_t x = 0; x < width; x += 2) {
                int b0 = row[0], g0 = row[1], r0 = row[2];
                int b1 = row[4], g1 = row[5], r1 = row[6];
                row += 8;

                int y0, y1, cb, cr;
                int rm = r0 + r1, gm = g0 + g1, bm = b0 + b1;
                if (bt601) {
                    y0 = 64 + ((263 * r0 + 516 * g0 + 100 * b0 + 128) >> 8);
                    y1 = 64 + ((263 * r1 + 516 * g1 + 100 * b1 + 128) >> 8);
                    cb = 512 + ((-152 * rm - 298 * gm + 450 * bm + 256) >> 9);
                    cr = 512 + ((450 * rm - 377 * gm - 73 * bm + 256) >> 9);
                } else {
                    y0 = 64 + ((187 * r0 + 629 * g0 + 63 * b0 + 128) >> 8);
                    y1 = 64 + ((187 * r1 + 629 * g1 + 63 * b1 + 128) >> 8);
                    cb = 512 + ((-103 * rm - 347 * gm + 450 * bm + 256) >> 9);
                    cr = 512 + ((450 * rm - 409 * gm - 41 * bm + 256) >> 9);
                }

                y0 = std::clamp(y0, 64, 940);
                y1 = std::clamp(y1, 64, 940);
                cb = std::clamp(cb, 64, 960);
                cr = std::clamp(cr, 64, 960);

                int dec_cb, dec_y0, dec_cr, dec_y1;
                out[0] = encode_sample(tbl_cb, cb, dec_cb);
                out[1] = encode_sample(tbl_y0, y0, dec_y0);
                out[2] = encode_sample(tbl_cr, cr, dec_cr);
                out[3] = encode_sample(tbl_y1, y1, dec_y1);

                tbl_cb = next_table(dec_cb);
                tbl_y0 = next_table(dec_y0);
                tbl_cr = next_table(dec_cr);
                tbl_y1 = next_table(dec_y1);
                out += 4;
            }
        }
    };
    const uint32_t n = (width * height >= 1280u * 720u) ? 4u : 1u;
    if (n == 1u) { slice(0, height); return; }
    std::vector<std::thread> ts;
    ts.reserve(n - 1);
    uint32_t step = (height + n - 1) / n;
    for (uint32_t i = 1; i < n; ++i) {
        uint32_t ys = i * step, ye = std::min(height, ys + step);
        if (ys < ye) ts.emplace_back([&, ys, ye] { slice(ys, ye); });
    }
    slice(0, std::min(height, step));
    for (auto& t : ts) t.join();
}

// Promote 8-bit UYVY (shifted left by 2 to 10-bit) and encode as Blackmagic IP10 10:8
inline void encode_uyvy8_to_ip10(const uint8_t* uyvy, uint32_t width, uint32_t height, uint8_t* dst) {
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = uyvy + static_cast<size_t>(y) * (width * 2);
        uint8_t* out = dst + static_cast<size_t>(y) * (width * 2);
        int tbl_cb = kDefaultTable;
        int tbl_y0 = kDefaultTable;
        int tbl_cr = kDefaultTable;
        int tbl_y1 = kDefaultTable;

        for (uint32_t x = 0; x < width; x += 2) {
            int dec_cb, dec_y0, dec_cr, dec_y1;
            out[0] = encode_sample(tbl_cb, static_cast<int>(row[0]) << 2, dec_cb);
            out[1] = encode_sample(tbl_y0, static_cast<int>(row[1]) << 2, dec_y0);
            out[2] = encode_sample(tbl_cr, static_cast<int>(row[2]) << 2, dec_cr);
            out[3] = encode_sample(tbl_y1, static_cast<int>(row[3]) << 2, dec_y1);

            tbl_cb = next_table(dec_cb);
            tbl_y0 = next_table(dec_y0);
            tbl_cr = next_table(dec_cr);
            tbl_y1 = next_table(dec_y1);
            row += 4;
            out += 4;
        }
    }
}

} // namespace ip10
} // namespace win2110
