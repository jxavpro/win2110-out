#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <cstring>
#include <algorithm>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <intrin.h>

#include "config.hpp"

namespace win2110 {

// Winsock Registered I/O (RIO) zero-copy host-RAM -> NIC UDP sender.
// Pre-registers a contiguous pinned ring buffer with the Windows kernel so packets
// can be written directly into the registered slot and submitted in batches with
// RIO_MSG_DEFER + RIO_MSG_COMMIT_ONLY (dramatically fewer syscalls & lower CPU).
// Falls back cleanly to standard RtpSocket if the OS/driver rejects RIO.
class RioUdpSocket {
public:
    static constexpr uint32_t kRingSlots = 512;
    static constexpr uint32_t kSlotStride = 1536; // > max 1440-byte RTP packet, cache-line aligned

    RioUdpSocket() = default;
    ~RioUdpSocket() { close(); }

    RioUdpSocket(const RioUdpSocket&) = delete;
    RioUdpSocket& operator=(const RioUdpSocket&) = delete;

    bool open(const std::string& local_ip,
              const std::string& dest_ip,
              uint16_t dest_port,
              int ttl,
              bool multicast_loop,
              bool enable_dscp,
              uint8_t tos_byte,
              int sndbuf_bytes,
              std::string& err_out) {
        close();

        sock_ = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_REGISTERED_IO);
        if (sock_ == INVALID_SOCKET) {
            err_out = "WSASocketW(RIO) failed: " + std::to_string(WSAGetLastError());
            return false;
        }

        // Load RIO extension function table
        GUID guid = WSAID_MULTIPLE_RIO;
        DWORD bytes = 0;
        if (WSAIoctl(sock_,
                     SIO_GET_MULTIPLE_EXTENSION_FUNCTION_POINTER,
                     &guid, sizeof(guid),
                     &rio_, sizeof(rio_),
                     &bytes, nullptr, nullptr) != 0) {
            err_out = "WSAIoctl(WSAID_MULTIPLE_RIO) failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        setsockopt(sock_, SOL_SOCKET, SO_SNDBUF,
                   reinterpret_cast<const char*>(&sndbuf_bytes), sizeof(sndbuf_bytes));

        BOOL reuse = TRUE;
        setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        if (enable_dscp) {
            int tos = tos_byte;
            setsockopt(sock_, IPPROTO_IP, IP_TOS,
                       reinterpret_cast<const char*>(&tos), sizeof(tos));
        }

        sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_port = 0;
        if (!local_ip.empty() && local_ip != "0.0.0.0") {
            if (inet_pton(AF_INET, local_ip.c_str(), &local.sin_addr) != 1) {
                err_out = "Invalid local IP: " + local_ip;
                close();
                return false;
            }
        } else {
            local.sin_addr.s_addr = INADDR_ANY;
        }
        if (bind(sock_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
            err_out = "bind(" + local_ip + ") failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        if (is_multicast_ip(dest_ip)) {
            DWORD mcast_ttl = static_cast<DWORD>(std::clamp(ttl, 1, 255));
            setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_TTL,
                       reinterpret_cast<const char*>(&mcast_ttl), sizeof(mcast_ttl));
            DWORD loop = multicast_loop ? 1 : 0;
            setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_LOOP,
                       reinterpret_cast<const char*>(&loop), sizeof(loop));
            if (!local_ip.empty() && local_ip != "0.0.0.0") {
                in_addr iface {};
                inet_pton(AF_INET, local_ip.c_str(), &iface);
                if (setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_IF,
                               reinterpret_cast<const char*>(&iface), sizeof(iface)) == SOCKET_ERROR) {
                    err_out = "IP_MULTICAST_IF failed: " + std::to_string(WSAGetLastError());
                    close();
                    return false;
                }
            }
        } else {
            DWORD uni_ttl = static_cast<DWORD>(std::clamp(ttl, 1, 255));
            setsockopt(sock_, IPPROTO_IP, IP_TTL,
                       reinterpret_cast<const char*>(&uni_ttl), sizeof(uni_ttl));
        }

        sockaddr_in dest {};
        dest.sin_family = AF_INET;
        dest.sin_port = htons(dest_port);
        if (inet_pton(AF_INET, dest_ip.c_str(), &dest.sin_addr) != 1) {
            err_out = "Invalid destination IP: " + dest_ip;
            close();
            return false;
        }
        if (connect(sock_, reinterpret_cast<sockaddr*>(&dest), sizeof(dest)) == SOCKET_ERROR) {
            err_out = "connect() failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        // Allocate page-aligned contiguous ring buffer and pin/register it with kernel once
        const size_t total_bytes = static_cast<size_t>(kRingSlots) * kSlotStride;
        ring_mem_ = static_cast<uint8_t*>(VirtualAlloc(nullptr, total_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!ring_mem_) {
            err_out = "VirtualAlloc(RIO ring) failed";
            close();
            return false;
        }

        buf_id_ = rio_.RIORegisterBuffer(reinterpret_cast<PCHAR>(ring_mem_), static_cast<DWORD>(total_bytes));
        if (buf_id_ == RIO_INVALID_BUFFERID) {
            err_out = "RIORegisterBuffer failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        cq_ = rio_.RIOCreateCompletionQueue(kRingSlots, nullptr);
        if (cq_ == RIO_INVALID_CQ) {
            err_out = "RIOCreateCompletionQueue failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        // Send-only request queue (0 receives, kRingSlots sends)
        rq_ = rio_.RIOCreateRequestQueue(sock_, 0, 1, kRingSlots, 1, cq_, cq_, nullptr);
        if (rq_ == RIO_INVALID_RQ) {
            err_out = "RIOCreateRequestQueue failed: " + std::to_string(WSAGetLastError());
            close();
            return false;
        }

        head_ = 0;
        in_flight_ = 0;
        deferred_ = 0;
        open_ = true;
        return true;
    }

    // Drain any completed sends from the Completion Queue without blocking
    inline void drain_completions() {
        RIORESULT results[64];
        for (;;) {
            ULONG n = rio_.RIODequeueCompletion(cq_, results, 64);
            if (n == 0 || n == RIO_CORRUPT_CQ) break;
            in_flight_ = (in_flight_ >= n) ? (in_flight_ - n) : 0;
        }
    }

    // Direct-write helper: acquire a registered ring slot pointer (returns nullptr if ring is full).
    // Caller writes packet directly into slot[0..len-1], then calls enqueue_slot(len, commit_now).
    inline uint8_t* acquire_slot() {
        if (in_flight_ >= kRingSlots - 16) {
            if (deferred_ > 0) flush();
            drain_completions();
            // Brief spin if ring is full (never stall 200ms like a blocking USB socket)
            for (int tries = 0; tries < 64 && in_flight_ >= kRingSlots - 1; ++tries) {
                _mm_pause();
                drain_completions();
            }
            if (in_flight_ >= kRingSlots - 1) return nullptr;
        }
        last_slot_ = head_;
        return ring_mem_ + static_cast<size_t>(head_) * kSlotStride;
    }

    inline bool enqueue_slot(uint32_t slot, int len, bool commit_now) {
        RIO_BUF rb {};
        rb.BufferId = buf_id_;
        rb.Offset = static_cast<ULONG>(static_cast<size_t>(slot) * kSlotStride);
        rb.Length = static_cast<ULONG>(len);

        DWORD flags = commit_now ? 0 : RIO_MSG_DEFER;
        if (!rio_.RIOSend(rq_, &rb, 1, flags, nullptr)) {
            return false;
        }
        ++in_flight_;
        head_ = (head_ + 1) % kRingSlots;
        if (commit_now) deferred_ = 0;
        else ++deferred_;
        return true;
    }

    inline uint32_t last_slot() const { return last_slot_; }

    // Copy + enqueue wrapper (for Leg B or simple callers)
    inline bool send_packet_batched(const uint8_t* data, int len, bool commit_now) {
        uint8_t* slot_ptr = acquire_slot();
        if (!slot_ptr) return false;
        std::memcpy(slot_ptr, data, static_cast<size_t>(len));
        return enqueue_slot(last_slot_, len, commit_now);
    }

    inline void flush() {
        if (!open_ || deferred_ == 0) return;
        rio_.RIOSend(rq_, nullptr, 0, RIO_MSG_COMMIT_ONLY, nullptr);
        deferred_ = 0;
    }

    bool is_open() const { return open_; }

    void close() {
        if (open_) {
            flush();
            drain_completions();
        }
        open_ = false;
        if (cq_ != RIO_INVALID_CQ && rio_.RIOCloseCompletionQueue) {
            rio_.RIOCloseCompletionQueue(cq_);
            cq_ = RIO_INVALID_CQ;
        }
        rq_ = RIO_INVALID_RQ;
        if (buf_id_ != RIO_INVALID_BUFFERID && rio_.RIODeregisterBuffer) {
            rio_.RIODeregisterBuffer(buf_id_);
            buf_id_ = RIO_INVALID_BUFFERID;
        }
        if (ring_mem_) {
            VirtualFree(ring_mem_, 0, MEM_RELEASE);
            ring_mem_ = nullptr;
        }
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

private:
    bool open_ = false;
    SOCKET sock_ = INVALID_SOCKET;
    RIO_EXTENSION_FUNCTION_TABLE rio_ {};
    uint8_t* ring_mem_ = nullptr;
    RIO_BUFFERID buf_id_ = RIO_INVALID_BUFFERID;
    RIO_CQ cq_ = RIO_INVALID_CQ;
    RIO_RQ rq_ = RIO_INVALID_RQ;

    uint32_t head_ = 0;
    uint32_t last_slot_ = 0;
    uint32_t in_flight_ = 0;
    uint32_t deferred_ = 0;
};

} // namespace win2110
