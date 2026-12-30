#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstring>
#include <algorithm>

#include <windows.h>

#include "rtp_socket.hpp"

namespace win2110 {

// RFC 3550 RTCP Sender Report (PT=200) + SDES CNAME (PT=202)
// Supports VSF TR-10-1 / TR-10-2 (IPMX) non-PTP timing recovery on RTP port + 1.
class RtcpSender {
public:
    RtcpSender() = default;

    bool open(const std::string& local_ip,
              const std::string& dest_ip,
              uint16_t rtcp_port,
              const std::string& local_ip_b,
              const std::string& dest_ip_b,
              uint16_t rtcp_port_b,
              bool st2022_7,
              int ttl,
              bool multicast_loop,
              bool enable_dscp,
              uint8_t tos_byte,
              uint32_t ssrc,
              uint32_t clock_rate,
              const std::string& cname,
              std::string& err_out) {
        ssrc_ = ssrc;
        clock_rate_ = clock_rate;
        cname_ = cname.empty() ? "win2110@localhost" : cname;
        if (cname_.size() > 250) cname_.resize(250);

        sock_a_.open(local_ip, dest_ip, rtcp_port, ttl, multicast_loop, enable_dscp, tos_byte, 256 * 1024, err_out);
        if (!sock_a_.is_open()) return false;

        if (st2022_7) {
            std::string err_b;
            sock_b_.open(local_ip_b, dest_ip_b, rtcp_port_b, ttl, multicast_loop, enable_dscp, tos_byte, 256 * 1024, err_b);
            if (!sock_b_.is_open()) {
                err_out = "RTCP leg B: " + err_b;
                return false;
            }
        }
        open_ = true;
        return true;
    }

    void close() {
        open_ = false;
        sock_a_.close();
        sock_b_.close();
    }

    bool is_open() const { return open_; }

    // Emit one compound RTCP packet: SR (28 bytes) + SDES CNAME (padded to 32-bit boundary)
    bool send_sr(uint32_t rtp_ts, uint32_t sender_pkts, uint32_t sender_octets, uint64_t* counter_out = nullptr) {
        if (!open_) return false;

        // Current wallclock time converted to NTP epoch (1900-01-01)
        auto now = std::chrono::system_clock::now().time_since_epoch();
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(now);
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - secs).count();
        constexpr uint64_t kUnixToNtp = 2208988800ULL;
        uint32_t ntp_sec = static_cast<uint32_t>(static_cast<uint64_t>(secs.count()) + kUnixToNtp);
        uint32_t ntp_frac = static_cast<uint32_t>((static_cast<uint64_t>(ns) << 32) / 1000000000ULL);

        // SDES CNAME chunk: SSRC(4) + type(1) + len(1) + cname(N) + END(1) + zero-pad to 4 bytes
        size_t sdes_body = 4 + 2 + cname_.size() + 1;
        size_t sdes_pad = (4 - (sdes_body % 4)) % 4;
        size_t sdes_total = 4 + sdes_body + sdes_pad; // +4 for RTCP header

        std::vector<uint8_t> pkt(28 + sdes_total, 0);

        // --- SR (PT=200, length=6 words = 28 bytes total) ---
        pkt[0] = 0x80; // V=2, P=0, RC=0
        pkt[1] = 200;  // SR
        pkt[2] = 0x00; pkt[3] = 0x06;
        write_be32(&pkt[4], ssrc_);
        write_be32(&pkt[8], ntp_sec);
        write_be32(&pkt[12], ntp_frac);
        write_be32(&pkt[16], rtp_ts);
        write_be32(&pkt[20], sender_pkts);
        write_be32(&pkt[24], sender_octets);

        // --- SDES (PT=202, SC=1) ---
        uint8_t* sd = &pkt[28];
        uint16_t sdes_len_words = static_cast<uint16_t>((sdes_total / 4) - 1);
        sd[0] = 0x81; // V=2, P=0, SC=1
        sd[1] = 202;  // SDES
        sd[2] = static_cast<uint8_t>((sdes_len_words >> 8) & 0xFF);
        sd[3] = static_cast<uint8_t>(sdes_len_words & 0xFF);
        write_be32(sd + 4, ssrc_);
        sd[8] = 1; // CNAME
        sd[9] = static_cast<uint8_t>(cname_.size());
        std::memcpy(sd + 10, cname_.data(), cname_.size());
        // END byte and padding are already 0

        const int len = static_cast<int>(pkt.size());
        bool ok_a = sock_a_.send_packet(pkt.data(), len);
        bool ok_b = sock_b_.is_open() ? sock_b_.send_packet(pkt.data(), len) : true;
        if (ok_a && counter_out) ++(*counter_out);
        return ok_a && ok_b;
    }

    uint32_t clock_rate() const { return clock_rate_; }

private:
    static void write_be32(uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
        p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
        p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
        p[3] = static_cast<uint8_t>(v & 0xFF);
    }

    bool open_ = false;
    uint32_t ssrc_ = 0;
    uint32_t clock_rate_ = 90000;
    std::string cname_;
    RtpSocket sock_a_;
    RtpSocket sock_b_;
};

} // namespace win2110
