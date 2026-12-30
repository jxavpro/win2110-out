#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <cmath>

namespace win2110 {

// Compact 5x7 ASCII bitmap glyphs for burned-in timecode & label
inline const uint8_t* glyph_5x7(char c) {
    static const uint8_t empty[7] = {0,0,0,0,0,0,0};
    struct Entry { char ch; uint8_t rows[7]; };
    static const Entry table[] = {
        {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
        {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
        {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
        {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
        {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
        {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
        {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
        {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
        {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
        {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
        {':', {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}},
        {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
        {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
        {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
        {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
        {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
        {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
        {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
        {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
        {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
        {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
        {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
        {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
        {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
        {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
        {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
        {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
        {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
        {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
        {'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},
        {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
        {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
        {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
        {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
        {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
        {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
        {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
        {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
        {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
        {'p', {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}},
        {'b', {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E}},
        {'i', {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}},
        {'t', {0x08,0x08,0x1C,0x08,0x08,0x09,0x06}},
    };
    char u = c;
    if (u >= 'a' && u <= 'z' && u != 'p' && u != 'b' && u != 'i' && u != 't') {
        u = static_cast<char>(u - 'a' + 'A');
    }
    for (const auto& e : table) {
        if (e.ch == u) return e.rows;
    }
    return empty;
}

class PatternSource {
public:
    PatternSource(uint32_t width, uint32_t height, uint32_t fps_num, uint32_t fps_den,
                  uint32_t bit_depth, std::string label)
        : w_(width), h_(height), fps_num_(fps_num), fps_den_(fps_den),
          bit_depth_(bit_depth), label_(std::move(label)) {
        base_bgra_.resize(static_cast<size_t>(w_) * h_ * 4);
        frame_bgra_.resize(static_cast<size_t>(w_) * h_ * 4);
        build_base_bars();
    }

    // Generates BGRA frame for frame_index
    const uint8_t* render(uint64_t frame_index) {
        std::memcpy(frame_bgra_.data(), base_bgra_.data(), base_bgra_.size());

        // Compute timecode HH:MM:SS:FF
        double fps = static_cast<double>(fps_num_) / static_cast<double>(fps_den_);
        uint32_t nom_fps = static_cast<uint32_t>(std::llround(fps));
        if (nom_fps == 0) nom_fps = 30;
        uint64_t ff = frame_index % nom_fps;
        uint64_t total_sec = frame_index / nom_fps;
        uint64_t ss = total_sec % 60;
        uint64_t mm = (total_sec / 60) % 60;
        uint64_t hh = (total_sec / 3600) % 24;

        char tc[32];
        std::snprintf(tc, sizeof(tc), "%02llu:%02llu:%02llu:%02llu", hh, mm, ss, ff);

        char info[64];
        std::snprintf(info, sizeof(info), "%ux%u %.2f %ubit", w_, h_, fps, bit_depth_);

        // Scale font sizes cleanly for any resolution (360p to 4K) with zero overlap
        int s_label = std::max(1, static_cast<int>(h_ / 220));
        int s_tc    = std::max(2, static_cast<int>(h_ / 140));
        int s_info  = std::max(1, static_cast<int>(h_ / 240));
        int pad_y   = std::max(6, static_cast<int>(h_ / 55));
        int gap_y   = std::max(5, static_cast<int>(h_ / 65));

        int h_label = 7 * s_label;
        int h_tc    = 7 * s_tc;
        int h_info  = 7 * s_info;

        int box_w = static_cast<int>(w_ * 0.62);
        int box_h = pad_y * 2 + h_label + gap_y + h_tc + gap_y + h_info;
        int box_x = static_cast<int>((w_ - box_w) / 2);
        int box_y = static_cast<int>((h_ * 0.36) - (box_h / 2));
        fill_rect_alpha(box_x, box_y, box_w, box_h, 12, 14, 18, 215);

        int cy = box_y + pad_y;
        draw_text_centered(label_, box_x, cy, box_w, s_label, 240, 240, 240);
        cy += h_label + gap_y;
        draw_text_centered(tc, box_x, cy, box_w, s_tc, 255, 220, 60);
        cy += h_tc + gap_y;
        draw_text_centered(info, box_x, cy, box_w, s_info, 140, 210, 255);

        // Smooth bouncing motion bar across lower third (for motion/tearing/sync verification)
        int track_y = static_cast<int>(h_ * 0.78);
        int track_h = std::max(8, static_cast<int>(h_ * 0.035));
        int bar_w = std::max(24, static_cast<int>(w_ * 0.04));
        int span = static_cast<int>(w_) - bar_w;
        int pos = static_cast<int>((frame_index * std::max(4u, w_ / 96)) % (span * 2));
        if (pos > span) pos = span * 2 - pos;
        fill_rect(0, track_y, static_cast<int>(w_), track_h, 24, 24, 28);
        fill_rect(pos, track_y, bar_w, track_h, 255, 255, 255);

        // Sync flash block on frame 0 of each second
        bool is_sync_flash = (ff == 0);
        int sq = std::max(24, static_cast<int>(h_ * 0.06));
        fill_rect(static_cast<int>(w_) - sq - 16, 16, sq, sq,
                  is_sync_flash ? 255 : 40,
                  is_sync_flash ? 255 : 40,
                  is_sync_flash ? 255 : 45);

        return frame_bgra_.data();
    }

private:
    void build_base_bars() {
        // 75% SMPTE/EBU-inspired color bars (R, G, B)
        const uint8_t bars[7][3] = {
            {191, 191, 191}, // White
            {191, 191, 0},   // Yellow
            {0,   191, 191}, // Cyan
            {0,   191, 0},   // Green
            {191, 0,   191}, // Magenta
            {191, 0,   0},   // Red
            {0,   0,   191}, // Blue
        };
        const uint8_t sub_bars[7][3] = {
            {0,   0,   191},
            {19,  19,  19},
            {191, 0,   191},
            {19,  19,  19},
            {0,   191, 191},
            {19,  19,  19},
            {191, 191, 191},
        };

        uint32_t split1 = static_cast<uint32_t>(h_ * 0.67);
        uint32_t split2 = static_cast<uint32_t>(h_ * 0.75);

        for (uint32_t y = 0; y < h_; ++y) {
            uint8_t* row = base_bgra_.data() + static_cast<size_t>(y) * w_ * 4;
            for (uint32_t x = 0; x < w_; ++x) {
                uint8_t r = 16, g = 16, b = 16;
                if (y < split1) {
                    int idx = std::min(6, static_cast<int>(x * 7 / w_));
                    r = bars[idx][0]; g = bars[idx][1]; b = bars[idx][2];
                } else if (y < split2) {
                    int idx = std::min(6, static_cast<int>(x * 7 / w_));
                    r = sub_bars[idx][0]; g = sub_bars[idx][1]; b = sub_bars[idx][2];
                } else {
                    // Bottom PLUGE / grayscale ramp
                    uint32_t q = (x * 4) / w_;
                    if (q == 0) { r = g = b = 16; }
                    else if (q == 1) { r = g = b = 235; }
                    else if (q == 2) { r = 32; g = 0; b = 80; }
                    else {
                        uint8_t v = static_cast<uint8_t>(((x - (w_ * 3) / 4) * 255) / std::max(1u, w_ / 4));
                        r = g = b = v;
                    }
                }
                row[x * 4 + 0] = b;
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = r;
                row[x * 4 + 3] = 255;
            }
        }
    }

    void fill_rect(int x0, int y0, int rw, int rh, uint8_t r, uint8_t g, uint8_t b) {
        int x1 = std::min(static_cast<int>(w_), x0 + rw);
        int y1 = std::min(static_cast<int>(h_), y0 + rh);
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        for (int y = y0; y < y1; ++y) {
            uint8_t* row = frame_bgra_.data() + static_cast<size_t>(y) * w_ * 4;
            for (int x = x0; x < x1; ++x) {
                row[x * 4 + 0] = b;
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = r;
                row[x * 4 + 3] = 255;
            }
        }
    }

    void fill_rect_alpha(int x0, int y0, int rw, int rh, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        int x1 = std::min(static_cast<int>(w_), x0 + rw);
        int y1 = std::min(static_cast<int>(h_), y0 + rh);
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        uint32_t inv = 255 - a;
        for (int y = y0; y < y1; ++y) {
            uint8_t* row = frame_bgra_.data() + static_cast<size_t>(y) * w_ * 4;
            for (int x = x0; x < x1; ++x) {
                row[x * 4 + 0] = static_cast<uint8_t>((row[x * 4 + 0] * inv + b * a) / 255);
                row[x * 4 + 1] = static_cast<uint8_t>((row[x * 4 + 1] * inv + g * a) / 255);
                row[x * 4 + 2] = static_cast<uint8_t>((row[x * 4 + 2] * inv + r * a) / 255);
                row[x * 4 + 3] = 255;
            }
        }
    }

    void draw_text_centered(const std::string& text, int bx, int by, int bw, int scale,
                            uint8_t r, uint8_t g, uint8_t b) {
        int total_w = static_cast<int>(text.size()) * 6 * scale - scale;
        int sx = bx + (bw - total_w) / 2;
        for (char c : text) {
            const uint8_t* g5 = glyph_5x7(c);
            for (int row = 0; row < 7; ++row) {
                uint8_t bits = g5[row];
                for (int col = 0; col < 5; ++col) {
                    if (bits & (1 << (4 - col))) {
                        fill_rect(sx + col * scale, by + row * scale, scale, scale, r, g, b);
                    }
                }
            }
            sx += 6 * scale;
        }
    }

    uint32_t w_;
    uint32_t h_;
    uint32_t fps_num_;
    uint32_t fps_den_;
    uint32_t bit_depth_;
    std::string label_;
    std::vector<uint8_t> base_bgra_;
    std::vector<uint8_t> frame_bgra_;
};

} // namespace win2110
