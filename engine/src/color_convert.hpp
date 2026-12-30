#pragma once

#include <cstdint>
#include <algorithm>
#include <vector>
#include <thread>

namespace win2110 {

// BT.709 narrow-range RGB -> YCbCr conversion constants (fixed-point Q10 = 1024)
// 8-bit:
//   Y  = 16  + (0.1826 R + 0.6142 G + 0.0620 B)
//   Cb = 128 + (-0.1006 R - 0.3386 G + 0.4392 B)
//   Cr = 128 + (0.4392 R - 0.3989 G - 0.0403 B)
// 10-bit = 4 * 8-bit equations:
//   Y  = 64  + 4 * (0.1826 R + 0.6142 G + 0.0620 B)
//   Cb = 512 + 4 * (-0.1006 R - 0.3386 G + 0.4392 B)
//   Cr = 512 + 4 * (0.4392 R - 0.3989 G - 0.0403 B)

inline void bgra_to_uyvy8(const uint8_t* bgra, int src_stride, uint32_t width, uint32_t height, uint8_t* dst) {
    auto slice = [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y) {
            const uint8_t* row = bgra + static_cast<size_t>(y) * src_stride;
            uint8_t* out = dst + static_cast<size_t>(y) * (width * 2);
            for (uint32_t x = 0; x < width; x += 2) {
                int b0 = row[0], g0 = row[1], r0 = row[2];
                int b1 = row[4], g1 = row[5], r1 = row[6];
                row += 8;

                int y0v = 16 + ((187 * r0 + 629 * g0 + 63 * b0 + 512) >> 10);
                int y1v = 16 + ((187 * r1 + 629 * g1 + 63 * b1 + 512) >> 10);

                int rm = (r0 + r1 + 1) >> 1;
                int gm = (g0 + g1 + 1) >> 1;
                int bm = (b0 + b1 + 1) >> 1;

                int cb = 128 + ((-103 * rm - 347 * gm + 450 * bm + 512) >> 10);
                int cr = 128 + ((450 * rm - 409 * gm - 41 * bm + 512) >> 10);

                out[0] = static_cast<uint8_t>(std::clamp(cb, 16, 240));
                out[1] = static_cast<uint8_t>(std::clamp(y0v, 16, 235));
                out[2] = static_cast<uint8_t>(std::clamp(cr, 16, 240));
                out[3] = static_cast<uint8_t>(std::clamp(y1v, 16, 235));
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

// Packs 2 pixels into 5 bytes RFC 4175 / ST 2110-20 10-bit YCbCr-4:2:2 pgroup:
// byte0: Cb0[9:2]
// byte1: Cb0[1:0] Y0[9:4]
// byte2: Y0[3:0]  Cr0[9:6]
// byte3: Cr0[5:0] Y1[9:8]
// byte4: Y1[7:0]
inline void pack_pgroup_10bit(uint16_t cb, uint16_t y0, uint16_t cr, uint16_t y1, uint8_t* out) {
    out[0] = static_cast<uint8_t>((cb >> 2) & 0xFF);
    out[1] = static_cast<uint8_t>(((cb & 0x03) << 6) | ((y0 >> 4) & 0x3F));
    out[2] = static_cast<uint8_t>(((y0 & 0x0F) << 4) | ((cr >> 6) & 0x0F));
    out[3] = static_cast<uint8_t>(((cr & 0x3F) << 2) | ((y1 >> 8) & 0x03));
    out[4] = static_cast<uint8_t>(y1 & 0xFF);
}

inline void bgra_to_ycbcr422_10(const uint8_t* bgra, int src_stride, uint32_t width, uint32_t height, uint8_t* dst) {
    const uint32_t dst_stride = (width / 2) * 5;
    auto slice = [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y) {
            const uint8_t* row = bgra + static_cast<size_t>(y) * src_stride;
            uint8_t* out = dst + static_cast<size_t>(y) * dst_stride;
            for (uint32_t x = 0; x < width; x += 2) {
                int b0 = row[0], g0 = row[1], r0 = row[2];
                int b1 = row[4], g1 = row[5], r1 = row[6];
                row += 8;

                int y0v = 64 + ((187 * r0 + 629 * g0 + 63 * b0 + 128) >> 8);
                int y1v = 64 + ((187 * r1 + 629 * g1 + 63 * b1 + 128) >> 8);

                int rm = r0 + r1;
                int gm = g0 + g1;
                int bm = b0 + b1;

                int cb = 512 + ((-103 * rm - 347 * gm + 450 * bm + 256) >> 9);
                int cr = 512 + ((450 * rm - 409 * gm - 41 * bm + 256) >> 9);

                pack_pgroup_10bit(
                    static_cast<uint16_t>(std::clamp(cb, 64, 960)),
                    static_cast<uint16_t>(std::clamp(y0v, 64, 940)),
                    static_cast<uint16_t>(std::clamp(cr, 64, 960)),
                    static_cast<uint16_t>(std::clamp(y1v, 64, 940)),
                    out
                );
                out += 5;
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

// Promote 8-bit UYVY to 10-bit ST 2110-20 packed (shift left 2)
inline void uyvy8_to_ycbcr422_10(const uint8_t* uyvy, uint32_t width, uint32_t height, uint8_t* dst) {
    const uint32_t dst_stride = (width / 2) * 5;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = uyvy + static_cast<size_t>(y) * (width * 2);
        uint8_t* out = dst + static_cast<size_t>(y) * dst_stride;
        for (uint32_t x = 0; x < width; x += 2) {
            uint16_t cb = static_cast<uint16_t>(row[0]) << 2;
            uint16_t y0 = static_cast<uint16_t>(row[1]) << 2;
            uint16_t cr = static_cast<uint16_t>(row[2]) << 2;
            uint16_t y1 = static_cast<uint16_t>(row[3]) << 2;
            pack_pgroup_10bit(cb, y0, cr, y1, out);
            row += 4;
            out += 5;
        }
    }
}

// Fast nearest/precomputed-index scale for BGRA images (when monitor resolution != ST 2110 output resolution)
inline void scale_bgra_nn(const uint8_t* src, uint32_t src_w, uint32_t src_h, int src_stride,
                          uint8_t* dst, uint32_t dst_w, uint32_t dst_h,
                          std::vector<uint32_t>& xmap) {
    if (xmap.size() != dst_w) {
        xmap.resize(dst_w);
        for (uint32_t x = 0; x < dst_w; ++x) {
            xmap[x] = (static_cast<uint64_t>(x) * src_w / dst_w) * 4;
        }
    }
    const uint32_t* xm = xmap.data();
    for (uint32_t y = 0; y < dst_h; ++y) {
        uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * src_h / dst_h);
        const uint8_t* srow = src + static_cast<size_t>(sy) * src_stride;
        uint32_t* drow = reinterpret_cast<uint32_t*>(dst + static_cast<size_t>(y) * (dst_w * 4));
        for (uint32_t x = 0; x < dst_w; ++x) {
            drow[x] = *reinterpret_cast<const uint32_t*>(srow + xm[x]);
        }
    }
}

} // namespace win2110
