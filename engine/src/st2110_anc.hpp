#pragma once

#include <cstdint>
#include <vector>
#include <atomic>
#include <cstring>
#include <cmath>
#include <algorithm>

#include "config.hpp"
#include "rtp_socket.hpp"

namespace win2110 {

struct AncStats {
    std::atomic<uint64_t> packets_sent {0};
    std::atomic<uint64_t> bytes_sent {0};
    std::atomic<uint64_t> send_errors {0};
};

// SMPTE ST 2110-40 / RFC 8331 Ancillary Data RTP Sender
// Generates standards-compliant ST 291 ANC packets:
//   - RP 188 / SMPTE ST 12M-2 Timecode (DID=0x60, SDID=0x60)
//   - EIA-708 Closed Captioning CDP (DID=0x61, SDID=0x01)
//   - SMPTE ST 352 Payload ID / VPID (DID=0x41, SDID=0x01)
//   - HDR Static Metadata (DID=0x51, SDID=0x01)
// Supports ST 2022-7 dual-leg redundant transmission (sock_a + optional sock_b).
class St2110AncSender {
public:
    St2110AncSender(const Config& cfg, RtpSocket& sock_a, RtpSocket* sock_b, AncStats& stats)
        : cfg_(cfg), sock_a_(sock_a), sock_b_(sock_b), stats_(stats) {}

    void send_frame_anc(uint64_t frame_index, uint32_t rtp_ts, uint8_t field_num = 0) {
        std::vector<uint8_t> rfc_payload;
        rfc_payload.reserve(512);

        uint8_t anc_count = 0;

        // Placeholders for RFC 8331 payload header (8 bytes):
        // [0..1] Extended Sequence Number
        // [2..3] Length (bytes after RFC 8331 8-byte header, excluding padding)
        // [4]    ANC_Count
        // [5]    F (2 bits: 0=prog, 2=field1, 3=field2) | reserved (6 bits)
        // [6..7] reserved
        const uint16_t seq_lo = static_cast<uint16_t>(seq_ & 0xFFFF);
        const uint16_t seq_hi = static_cast<uint16_t>((seq_ >> 16) & 0xFFFF);

        std::vector<uint8_t> body;
        body.reserve(512);

        const uint16_t line_num = cfg_.interlaced ? (field_num == 0 ? 9 : 572) : 9;

        if (cfg_.anc_timecode) {
            append_anc_packet(body, 0x60, 0x60, line_num, 0, build_rp188_timecode_udw(frame_index));
            ++anc_count;
        }
        if (cfg_.anc_captions) {
            append_anc_packet(body, 0x61, 0x01, static_cast<uint16_t>(line_num + 1), 0, build_eia708_cdp_udw(frame_index));
            ++anc_count;
        }
        if (cfg_.anc_hdr_meta) {
            append_anc_packet(body, 0x41, 0x01, static_cast<uint16_t>(line_num + 2), 0, build_st352_vpid_udw());
            ++anc_count;
            append_anc_packet(body, 0x51, 0x01, static_cast<uint16_t>(line_num + 3), 0, build_hdr_static_meta_udw());
            ++anc_count;
        }

        if (anc_count == 0) return;

        // Build full RTP + RFC 8331 packet
        std::vector<uint8_t> pkt;
        pkt.resize(12 + 8 + body.size(), 0);

        pkt[0] = 0x80; // V=2
        pkt[1] = static_cast<uint8_t>(0x80 | (cfg_.anc_pt & 0x7F)); // M=1 (last/only packet of frame/field)
        pkt[2] = static_cast<uint8_t>((seq_lo >> 8) & 0xFF);
        pkt[3] = static_cast<uint8_t>(seq_lo & 0xFF);
        pkt[4] = static_cast<uint8_t>((rtp_ts >> 24) & 0xFF);
        pkt[5] = static_cast<uint8_t>((rtp_ts >> 16) & 0xFF);
        pkt[6] = static_cast<uint8_t>((rtp_ts >> 8) & 0xFF);
        pkt[7] = static_cast<uint8_t>(rtp_ts & 0xFF);
        pkt[8] = static_cast<uint8_t>((cfg_.anc_ssrc >> 24) & 0xFF);
        pkt[9] = static_cast<uint8_t>((cfg_.anc_ssrc >> 16) & 0xFF);
        pkt[10] = static_cast<uint8_t>((cfg_.anc_ssrc >> 8) & 0xFF);
        pkt[11] = static_cast<uint8_t>(cfg_.anc_ssrc & 0xFF);

        // RFC 8331 header
        pkt[12] = static_cast<uint8_t>((seq_hi >> 8) & 0xFF);
        pkt[13] = static_cast<uint8_t>(seq_hi & 0xFF);
        uint16_t body_len = static_cast<uint16_t>(body.size());
        pkt[14] = static_cast<uint8_t>((body_len >> 8) & 0xFF);
        pkt[15] = static_cast<uint8_t>(body_len & 0xFF);
        pkt[16] = anc_count;
        uint8_t f_bits = cfg_.interlaced ? (field_num == 0 ? 0x02 : 0x03) : 0x00;
        pkt[17] = static_cast<uint8_t>(f_bits << 6);
        pkt[18] = 0;
        pkt[19] = 0;

        std::memcpy(pkt.data() + 20, body.data(), body.size());

        const int len = static_cast<int>(pkt.size());
        bool ok_a = sock_a_.send_packet(pkt.data(), len);
        bool ok_b = (!sock_b_ || !sock_b_->is_open()) ? true : sock_b_->send_packet(pkt.data(), len);

        if (ok_a && ok_b) {
            stats_.packets_sent.fetch_add(1, std::memory_order_relaxed);
            stats_.bytes_sent.fetch_add(static_cast<uint64_t>(len), std::memory_order_relaxed);
        } else {
            stats_.send_errors.fetch_add(1, std::memory_order_relaxed);
        }
        ++seq_;
    }

private:
    // SMPTE ST 291 even parity bit (bit 8 = even parity of bits 7..0; bit 9 = ~bit 8)
    static uint16_t to_10bit_parity(uint8_t b) {
        uint8_t p = b;
        p ^= p >> 4;
        p ^= p >> 2;
        p ^= p >> 1;
        uint16_t b8 = p & 1;
        uint16_t b9 = b8 ^ 1;
        return static_cast<uint16_t>((b9 << 9) | (b8 << 8) | b);
    }

    // Simple MSB-first bit writer for RFC 8331 10-bit words + 32-bit word alignment
    struct BitWriter {
        std::vector<uint8_t>& out;
        uint64_t acc = 0;
        int bits = 0;
        void write_bits(uint32_t val, int count) {
            acc = (acc << count) | (val & ((1u << count) - 1u));
            bits += count;
            while (bits >= 8) {
                bits -= 8;
                out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
            }
        }
        void align32(size_t start_size) {
            if (bits > 0) {
                out.push_back(static_cast<uint8_t>((acc << (8 - bits)) & 0xFF));
                bits = 0;
                acc = 0;
            }
            while ((out.size() - start_size) % 4 != 0) {
                out.push_back(0x00);
            }
        }
    };

    static void append_anc_packet(std::vector<uint8_t>& body,
                                  uint8_t did,
                                  uint8_t sdid,
                                  uint16_t line_number,
                                  uint16_t horiz_offset,
                                  const std::vector<uint8_t>& udw_bytes) {
        size_t start = body.size();
        BitWriter bw { body };
        // RFC 8331 ANC packet header (32 bits)
        bw.write_bits(0, 1);                  // C = 0 (luma / Y)
        bw.write_bits(line_number & 0x7FF, 11);
        bw.write_bits(horiz_offset & 0xFFF, 12);
        bw.write_bits(0, 1);                  // S = 0 (not specified)
        bw.write_bits(0, 7);                  // StreamNum = 0

        uint16_t w_did  = to_10bit_parity(did);
        uint16_t w_sdid = to_10bit_parity(sdid);
        uint16_t w_dc   = to_10bit_parity(static_cast<uint8_t>(udw_bytes.size() & 0xFF));

        bw.write_bits(w_did, 10);
        bw.write_bits(w_sdid, 10);
        bw.write_bits(w_dc, 10);

        uint16_t sum = (w_did + w_sdid + w_dc) & 0x1FF;
        for (uint8_t u : udw_bytes) {
            uint16_t wu = to_10bit_parity(u);
            bw.write_bits(wu, 10);
            sum = (sum + wu) & 0x1FF;
        }

        // Checksum word (bit 9 = ~bit 8)
        uint16_t cs_b8 = (sum >> 8) & 1;
        uint16_t cs = static_cast<uint16_t>(((cs_b8 ^ 1) << 9) | sum);
        bw.write_bits(cs, 10);
        bw.align32(start);
    }

    // RP 188 / SMPTE ST 12M-2 ATC_VITC (16 UDW bytes containing BCD HH:MM:SS:FF)
    std::vector<uint8_t> build_rp188_timecode_udw(uint64_t frame_index) const {
        uint32_t nom_fps = static_cast<uint32_t>(std::llround(cfg_.fps()));
        if (nom_fps == 0) nom_fps = 30;
        uint8_t ff = static_cast<uint8_t>(frame_index % nom_fps);
        uint64_t sec_total = frame_index / nom_fps;
        uint8_t ss = static_cast<uint8_t>(sec_total % 60);
        uint8_t mm = static_cast<uint8_t>((sec_total / 60) % 60);
        uint8_t hh = static_cast<uint8_t>((sec_total / 3600) % 24);
        bool drop_frame = (cfg_.fps_den == 1001) && (nom_fps == 30 || nom_fps == 60);

        // 16-byte DBB1/DBB2 + 64-bit timecode in upper nibbles per ST 12M-2
        uint8_t tc_nibbles[8] = {
            static_cast<uint8_t>(ff % 10),
            static_cast<uint8_t>(((ff / 10) & 0x03) | (drop_frame ? 0x04 : 0x00)),
            static_cast<uint8_t>(ss % 10),
            static_cast<uint8_t>((ss / 10) & 0x07),
            static_cast<uint8_t>(mm % 10),
            static_cast<uint8_t>((mm / 10) & 0x07),
            static_cast<uint8_t>(hh % 10),
            static_cast<uint8_t>((hh / 10) & 0x03),
        };
        std::vector<uint8_t> udw(16, 0x00);
        for (int i = 0; i < 8; ++i) {
            udw[i * 2]     = static_cast<uint8_t>((tc_nibbles[i] & 0x0F) << 4);
            udw[i * 2 + 1] = 0x00;
        }
        // DBB1 = 0x00 (ATC_LTC/VITC)
        udw[1] = 0x00;
        return udw;
    }

    // Minimal valid CEA-708 CDP packet (header 0x96 0x69, sequence counter, footer 0x74 + checksum)
    std::vector<uint8_t> build_eia708_cdp_udw(uint64_t frame_index) const {
        uint8_t fps_code = 0x5F; // 30 fps default
        int nom = static_cast<int>(std::llround(cfg_.fps()));
        if (nom == 24) fps_code = 0x2F;
        else if (nom == 25) fps_code = 0x3F;
        else if (nom == 30) fps_code = 0x5F;
        else if (nom == 50) fps_code = 0x6F;
        else if (nom == 60) fps_code = 0x8F;

        uint16_t cdp_seq = static_cast<uint16_t>(frame_index & 0xFFFF);
        std::vector<uint8_t> cdp = {
            0x96, 0x69,                                   // CDP identifier
            0x0B,                                         // length = 11
            fps_code,                                     // frame rate
            0x43,                                         // flags (cc_data present + seq)
            static_cast<uint8_t>((cdp_seq >> 8) & 0xFF),
            static_cast<uint8_t>(cdp_seq & 0xFF),
            0x74,                                         // footer ID
            static_cast<uint8_t>((cdp_seq >> 8) & 0xFF),
            static_cast<uint8_t>(cdp_seq & 0xFF),
            0x00                                          // checksum placeholder
        };
        uint8_t sum = 0;
        for (size_t i = 0; i < cdp.size() - 1; ++i) sum = static_cast<uint8_t>(sum + cdp[i]);
        cdp.back() = static_cast<uint8_t>(0x100 - sum);
        return cdp;
    }

    // SMPTE ST 352 Payload Identifier (4 bytes) — uses 3G-SDI Level A (0x89) for 1080p50/59.94/60
    std::vector<uint8_t> build_st352_vpid_udw() const {
        const double fps = cfg_.fps();
        uint8_t b1 = 0x85; // 1080-line 1.5G HD-SDI
        if (cfg_.width >= 3840) {
            b1 = 0xC1; // UHD 2160p
        } else if (cfg_.height <= 576) {
            b1 = 0x81; // SD 525i/625i (ST 259)
        } else if (cfg_.height == 720) {
            b1 = 0x84; // 720p (ST 292-1)
        } else if (cfg_.height >= 1080 && !cfg_.interlaced && fps > 30.5) {
            b1 = 0x89; // 1080p 50/59.94/60 3G-SDI Level A Direct Mapping (ST 425-1)
        }

        // Byte 2: bit7 = progressive transport, bit6 = progressive picture, bits3..0 = ST 352 rate code
        uint8_t scan_bits = cfg_.psf ? 0x40 : (cfg_.interlaced ? 0x00 : 0xC0);
        uint8_t rate_code = 0x07; // 30 fps fallback
        if (std::abs(fps - (24000.0 / 1001.0)) < 0.05)      rate_code = 0x02;
        else if (std::abs(fps - 24.0) < 0.05)               rate_code = 0x03;
        else if (std::abs(fps - (48000.0 / 1001.0)) < 0.05) rate_code = 0x04;
        else if (std::abs(fps - 25.0) < 0.05)               rate_code = 0x05;
        else if (std::abs(fps - (30000.0 / 1001.0)) < 0.05) rate_code = 0x06;
        else if (std::abs(fps - 30.0) < 0.05)               rate_code = 0x07;
        else if (std::abs(fps - 48.0) < 0.05)               rate_code = 0x08;
        else if (std::abs(fps - 50.0) < 0.05)               rate_code = 0x09;
        else if (std::abs(fps - (60000.0 / 1001.0)) < 0.05) rate_code = 0x0A;
        else if (std::abs(fps - 60.0) < 0.05)               rate_code = 0x0B;

        uint8_t b2 = static_cast<uint8_t>(scan_bits | rate_code);
        uint8_t b3 = 0x00; // 4:2:2 YCbCr
        uint8_t b4 = (cfg_.bit_depth == 10) ? 0x01 : 0x00;
        return { b1, b2, b3, b4 };
    }

    // HDR Static Metadata placeholder packet (CTA-861.3 Type 1 infoframe for SDR/HLG/PQ signaling)
    std::vector<uint8_t> build_hdr_static_meta_udw() const {
        uint8_t eotf = 0x00; // SDR BT.709
        if (cfg_.tcs == "PQ") eotf = 0x02;
        else if (cfg_.tcs == "HLG") eotf = 0x03;
        return {
            0x87, 0x01, 0x1A, // DRM InfoFrame header
            eotf, 0x00,       // EOTF, Static Metadata Descriptor Type 1
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
    }

    const Config& cfg_;
    RtpSocket& sock_a_;
    RtpSocket* sock_b_;
    AncStats& stats_;
    uint32_t seq_ = 0;
};

} // namespace win2110
