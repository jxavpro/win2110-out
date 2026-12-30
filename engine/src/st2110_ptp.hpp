#pragma once

#include <cstdint>
#include <string>
#include <atomic>
#include <thread>
#include <mutex>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cmath>

#include <winsock2.h>
#include <ws2tcpip.h>

namespace win2110 {

struct PtpStatus {
    bool locked = false;
    uint8_t domain = 127;
    std::string gm_id;       // e.g. "00-11-22-FF-FE-33-44-55"
    int64_t offset_us = 0;   // smoothed offset from local system clock
    uint32_t sync_count = 0;
    uint32_t st2059_tlvs = 0;
};

// Software IEEE 1588-2008 (PTP v2) + SMPTE ST 2059-1 / ST 2059-2 follower.
// Listens on UDP 319 (Event) & 320 (General) multicast 224.0.1.129 to track a Grandmaster
// and provide ST 2059-1 epoch-aligned TAI nanoseconds for RTP timestamps.
// Note: Software timestamping on a regular Windows NIC gives ~sub-ms accuracy, not hardware ns lock.
class PtpFollower {
public:
    PtpFollower(uint8_t domain, const std::string& local_ip)
        : domain_(domain), local_ip_(local_ip) {}

    ~PtpFollower() { stop(); }

    void start() {
        stop_flag_.store(false);
        event_thread_ = std::thread([this] { listen_port(319, true); });
        general_thread_ = std::thread([this] { listen_port(320, false); });
    }

    void stop() {
        stop_flag_.store(true);
        if (sock_319_ != INVALID_SOCKET) { closesocket(sock_319_); sock_319_ = INVALID_SOCKET; }
        if (sock_320_ != INVALID_SOCKET) { closesocket(sock_320_); sock_320_ = INVALID_SOCKET; }
        if (event_thread_.joinable()) event_thread_.join();
        if (general_thread_.joinable()) general_thread_.join();
    }

    bool is_locked() const {
        return locked_.load(std::memory_order_relaxed);
    }

    uint64_t tai_now_ns() const {
        // System UTC -> TAI (+37 leap seconds) + measured PTP offset (only if GM uses real TAI epoch)
        auto now = std::chrono::system_clock::now();
        int64_t utc_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        int64_t tai_ns = utc_ns + 37LL * 1000000000LL;
        if (locked_.load(std::memory_order_relaxed) && gm_epoch_valid_.load(std::memory_order_relaxed)) {
            tai_ns += smoothed_offset_ns_.load(std::memory_order_relaxed);
        }
        return static_cast<uint64_t>(tai_ns < 0 ? 0 : tai_ns);
    }

    // ST 2059-1 media clock timestamp helper
    uint32_t rtp_timestamp(uint32_t clock_rate_hz) const {
        uint64_t ns = tai_now_ns();
        // Split seconds & sub-second ns to avoid uint64 overflow
        uint64_t sec = ns / 1000000000ULL;
        uint64_t rem = ns % 1000000000ULL;
        uint64_t ticks = sec * clock_rate_hz + (rem * clock_rate_hz) / 1000000000ULL;
        return static_cast<uint32_t>(ticks & 0xFFFFFFFFULL);
    }

    PtpStatus status() const {
        std::lock_guard<std::mutex> lock(mtx_);
        PtpStatus s;
        s.locked = locked_.load(std::memory_order_relaxed);
        s.domain = domain_;
        s.gm_id = gm_id_;
        s.offset_us = smoothed_offset_ns_.load(std::memory_order_relaxed) / 1000LL;
        s.sync_count = sync_count_;
        s.st2059_tlvs = st2059_tlvs_;
        return s;
    }

    std::string status_error() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return last_err_;
    }

private:
    static uint64_t read_u48_be(const uint8_t* p) {
        return (uint64_t(p[0]) << 40) | (uint64_t(p[1]) << 32) | (uint64_t(p[2]) << 24) |
               (uint64_t(p[3]) << 16) | (uint64_t(p[4]) << 8)  | uint64_t(p[5]);
    }

    static uint32_t read_u32_be(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    static uint16_t read_u16_be(const uint8_t* p) {
        return static_cast<uint16_t>((uint16_t(p[0]) << 8) | p[1]);
    }

    static std::string format_clock_id(const uint8_t* p) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%02X-%02X-%02X-%02X-%02X-%02X-%02X-%02X",
                      p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        return buf;
    }

    static int64_t local_tai_ns() {
        auto now = std::chrono::system_clock::now();
        int64_t utc_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        return utc_ns + 37LL * 1000000000LL;
    }

    void listen_port(uint16_t port, bool is_event) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) {
            std::lock_guard<std::mutex> lock(mtx_);
            last_err_ = "PTP socket(" + std::to_string(port) + ") failed";
            return;
        }

        BOOL reuse = TRUE;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        DWORD rcv_timeout = 500;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_timeout), sizeof(rcv_timeout));

        sockaddr_in bind_addr {};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_port = htons(port);
        bind_addr.sin_addr.s_addr = INADDR_ANY;

        if (bind(s, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
            std::lock_guard<std::mutex> lock(mtx_);
            last_err_ = "PTP bind(" + std::to_string(port) + ") failed: " + std::to_string(WSAGetLastError());
            closesocket(s);
            return;
        }

        ip_mreq mreq {};
        inet_pton(AF_INET, "224.0.1.129", &mreq.imr_multiaddr);
        if (!local_ip_.empty() && local_ip_ != "0.0.0.0") {
            inet_pton(AF_INET, local_ip_.c_str(), &mreq.imr_interface);
        } else {
            mreq.imr_interface.s_addr = INADDR_ANY;
        }
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));

        if (is_event) sock_319_ = s;
        else sock_320_ = s;

        uint8_t buf[1500];
        while (!stop_flag_.load(std::memory_order_relaxed)) {
            sockaddr_in from {};
            int flen = sizeof(from);
            int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &flen);
            if (n < 34) {
                // Check timeout unlock (> 5s without Sync)
                auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                int64_t last = last_sync_ms_.load(std::memory_order_relaxed);
                if (last > 0 && now_ms - last > 5000) {
                    locked_.store(false, std::memory_order_relaxed);
                }
                continue;
            }

            int64_t rx_tai_ns = local_tai_ns();
            uint8_t msg_type = buf[0] & 0x0F;
            uint8_t version  = buf[1] & 0x0F;
            uint8_t domain   = buf[4];
            if (version != 2 || domain != domain_) continue;

            uint16_t flags = read_u16_be(buf + 6);
            bool two_step = (flags & 0x0200) != 0;
            uint16_t seq_id = read_u16_be(buf + 30);
            std::string clock_id = format_clock_id(buf + 20);

            if (is_event && msg_type == 0x0 && n >= 44) { // Sync
                if (!two_step) {
                    // 1-step Sync contains precise originTimestamp
                    int64_t tx_ns = static_cast<int64_t>(read_u48_be(buf + 34)) * 1000000000LL +
                                    static_cast<int64_t>(read_u32_be(buf + 40));
                    update_offset(tx_ns - rx_tai_ns, clock_id);
                } else {
                    std::lock_guard<std::mutex> lock(mtx_);
                    pending_sync_seq_ = seq_id;
                    pending_sync_rx_ns_ = rx_tai_ns;
                }
            } else if (!is_event && msg_type == 0x8 && n >= 44) { // Follow_Up
                int64_t tx_ns = static_cast<int64_t>(read_u48_be(buf + 34)) * 1000000000LL +
                                static_cast<int64_t>(read_u32_be(buf + 40));
                int64_t rx_match = 0;
                bool matched = false;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    if (pending_sync_seq_ == seq_id && pending_sync_rx_ns_ > 0) {
                        rx_match = pending_sync_rx_ns_;
                        matched = true;
                        pending_sync_rx_ns_ = 0;
                    }
                }
                if (matched) {
                    update_offset(tx_ns - rx_match, clock_id);
                }
            } else if (!is_event && msg_type == 0xB && n >= 64) { // Announce
                std::lock_guard<std::mutex> lock(mtx_);
                gm_id_ = format_clock_id(buf + 53);
                // Check for SMPTE ST 2059-2 organization extension TLV (0x00,0x68,0xF9 / orgSubType 1)
                for (int i = 64; i + 6 < n; ++i) {
                    if (buf[i] == 0x00 && buf[i + 1] == 0x03 && buf[i + 4] == 0x68 && buf[i + 5] == 0xF9) {
                        ++st2059_tlvs_;
                        break;
                    }
                }
            } else if (!is_event && msg_type == 0xD) { // Signaling (often carries ST 2059-2 TLV)
                std::lock_guard<std::mutex> lock(mtx_);
                ++st2059_tlvs_;
            }
        }

        setsockopt(s, IPPROTO_IP, IP_DROP_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
        closesocket(s);
    }

    void update_offset(int64_t raw_offset_ns, const std::string& clock_id) {
        // Some free-running GMs use zero/arbitrary epoch (|offset| > 24h). Measure relative drift instead of clamping to 1970!
        int64_t effective_offset_ns = raw_offset_ns;
        if (std::llabs(raw_offset_ns) > 86400LL * 1000000000LL) {
            gm_epoch_valid_.store(false, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(mtx_);
            if (!has_epoch_baseline_) {
                epoch_baseline_ns_ = raw_offset_ns;
                has_epoch_baseline_ = true;
            }
            effective_offset_ns = raw_offset_ns - epoch_baseline_ns_;
        } else {
            gm_epoch_valid_.store(true, std::memory_order_relaxed);
        }

        int64_t prev = smoothed_offset_ns_.load(std::memory_order_relaxed);
        int64_t next = (sync_count_ == 0 || std::llabs(effective_offset_ns - prev) > 500000000LL)
            ? effective_offset_ns
            : static_cast<int64_t>(prev * 0.85 + effective_offset_ns * 0.15);
        smoothed_offset_ns_.store(next, std::memory_order_relaxed);

        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        last_sync_ms_.store(now_ms, std::memory_order_relaxed);
        locked_.store(true, std::memory_order_relaxed);

        std::lock_guard<std::mutex> lock(mtx_);
        if (gm_id_.empty()) gm_id_ = clock_id;
        ++sync_count_;
    }

    uint8_t domain_;
    std::string local_ip_;
    std::atomic<bool> stop_flag_ {false};
    std::atomic<bool> locked_ {false};
    std::atomic<bool> gm_epoch_valid_ {true};
    std::atomic<int64_t> smoothed_offset_ns_ {0};
    std::atomic<int64_t> last_sync_ms_ {0};

    SOCKET sock_319_ = INVALID_SOCKET;
    SOCKET sock_320_ = INVALID_SOCKET;
    std::thread event_thread_;
    std::thread general_thread_;

    mutable std::mutex mtx_;
    std::string gm_id_;
    std::string last_err_;
    uint16_t pending_sync_seq_ = 0;
    int64_t pending_sync_rx_ns_ = 0;
    bool has_epoch_baseline_ = false;
    int64_t epoch_baseline_ns_ = 0;
    uint32_t sync_count_ = 0;
    uint32_t st2059_tlvs_ = 0;
};

} // namespace win2110
