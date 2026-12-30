#pragma once

#include <cstdint>
#include <string>
#include <stdexcept>
#include <cstring>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <intrin.h>

#include "config.hpp"

namespace win2110 {

class WinsockGuard {
public:
    WinsockGuard() {
        WSADATA wsa {};
        int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
        if (rc != 0) {
            throw std::runtime_error("WSAStartup failed: " + std::to_string(rc));
        }
    }
    ~WinsockGuard() {
        WSACleanup();
    }
    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;
};

class RtpSocket {
public:
    RtpSocket() = default;
    ~RtpSocket() { close(); }

    RtpSocket(const RtpSocket&) = delete;
    RtpSocket& operator=(const RtpSocket&) = delete;

    void open(const std::string& local_ip,
              const std::string& dest_ip,
              uint16_t dest_port,
              int ttl,
              bool multicast_loop,
              bool enable_dscp,
              uint8_t tos_byte,
              int sndbuf_bytes,
              std::string& err_out) {
        close();

        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) {
            err_out = "socket() failed: " + std::to_string(WSAGetLastError());
            return;
        }

        // Large send buffer to prevent transient kernel drops
        setsockopt(sock_, SOL_SOCKET, SO_SNDBUF,
                   reinterpret_cast<const char*>(&sndbuf_bytes), sizeof(sndbuf_bytes));

        // Reuse address
        BOOL reuse = TRUE;
        setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        // Optional DSCP/TOS marking (best effort on Windows without QoS policy)
        if (enable_dscp) {
            int tos = tos_byte;
            setsockopt(sock_, IPPROTO_IP, IP_TOS,
                       reinterpret_cast<const char*>(&tos), sizeof(tos));
        }

        // Bind to specific local NIC IP if provided
        sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_port = 0;
        if (!local_ip.empty() && local_ip != "0.0.0.0") {
            if (inet_pton(AF_INET, local_ip.c_str(), &local.sin_addr) != 1) {
                err_out = "Invalid local IP: " + local_ip;
                close();
                return;
            }
        } else {
            local.sin_addr.s_addr = INADDR_ANY;
        }

        if (bind(sock_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
            err_out = "bind(" + local_ip + ") failed: " + std::to_string(WSAGetLastError());
            close();
            return;
        }

        // Configure multicast options when destination is multicast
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
                    err_out = "IP_MULTICAST_IF(" + local_ip + ") failed: " + std::to_string(WSAGetLastError());
                    close();
                    return;
                }
            }
        } else {
            DWORD uni_ttl = static_cast<DWORD>(std::clamp(ttl, 1, 255));
            setsockopt(sock_, IPPROTO_IP, IP_TTL,
                       reinterpret_cast<const char*>(&uni_ttl), sizeof(uni_ttl));
        }

        std::memset(&dest_, 0, sizeof(dest_));
        dest_.sin_family = AF_INET;
        dest_.sin_port = htons(dest_port);
        if (inet_pton(AF_INET, dest_ip.c_str(), &dest_.sin_addr) != 1) {
            err_out = "Invalid destination IP: " + dest_ip;
            close();
            return;
        }

        // Connect UDP socket so send() skips per-packet route lookup
        if (connect(sock_, reinterpret_cast<sockaddr*>(&dest_), sizeof(dest_)) == SOCKET_ERROR) {
            err_out = "connect(" + dest_ip + ":" + std::to_string(dest_port) + ") failed: "
                      + std::to_string(WSAGetLastError());
            close();
            return;
        }

        // Set non-blocking mode so a congested NIC driver (e.g. USB 5GbE) can never freeze the TX thread for 200ms
        u_long nonblock = 1;
        ioctlsocket(sock_, FIONBIO, &nonblock);

        // Record actual resolved local IP (useful when local_ip was 0.0.0.0)
        sockaddr_in actual {};
        int alen = sizeof(actual);
        if (getsockname(sock_, reinterpret_cast<sockaddr*>(&actual), &alen) == 0) {
            char buf[INET_ADDRSTRLEN] = {};
            if (inet_ntop(AF_INET, &actual.sin_addr, buf, sizeof(buf))) {
                resolved_local_ip_ = buf;
            }
        }
    }

    inline bool send_packet(const uint8_t* data, int len) const {
        int rc = ::send(sock_, reinterpret_cast<const char*>(data), len, 0);
        if (rc == len) return true;
        if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            // Brief yield-retry once; if driver ring is still full, drop rather than hanging 200ms
            _mm_pause();
            rc = ::send(sock_, reinterpret_cast<const char*>(data), len, 0);
            return rc == len;
        }
        return false;
    }

    // Zero-copy scatter-gather send (e.g. 20-byte RTP header + direct pixel buffer pointer)
    inline bool send_packet_sg(const uint8_t* hdr, int hdr_len, const uint8_t* payload, int payload_len) const {
        WSABUF bufs[2];
        bufs[0].buf = const_cast<char*>(reinterpret_cast<const char*>(hdr));
        bufs[0].len = static_cast<ULONG>(hdr_len);
        bufs[1].buf = const_cast<char*>(reinterpret_cast<const char*>(payload));
        bufs[1].len = static_cast<ULONG>(payload_len);
        DWORD sent = 0;
        return ::WSASend(sock_, bufs, 2, &sent, 0, nullptr, nullptr) == 0 &&
               sent == static_cast<DWORD>(hdr_len + payload_len);
    }

    bool is_open() const { return sock_ != INVALID_SOCKET; }
    const std::string& resolved_local_ip() const { return resolved_local_ip_; }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

private:
    SOCKET sock_ = INVALID_SOCKET;
    sockaddr_in dest_ {};
    std::string resolved_local_ip_;
};

} // namespace win2110
