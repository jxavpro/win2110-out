#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

namespace win2110 {

enum class VideoSourceType {
    Pattern,
    Screen,
    Pipe
};

enum class AudioSourceType {
    Tone,
    Loopback,
    Pipe,
    Silence
};

enum class PipePixelFormat {
    BGRA,
    UYVY
};

enum class TrafficShapingType {
    Narrow,       // ST 2110-21 Type N  (2110TPN)
    NarrowLinear, // ST 2110-21 Type NL (2110TPNL)
    Wide          // ST 2110-21 Type W  (2110TPW)
};

enum class VideoCodecType {
    Raw,  // Uncompressed ST 2110-20 (raw/90000)
    IP10  // Blackmagic IP10 10:8 (ST 2110-22, vnd.blackmagic-design.ip10/90000)
};

struct NicInfo {
    std::string name;
    std::string description;
    std::string ip;
    std::string mac; // "aa-bb-cc-dd-ee-ff"
    uint64_t link_speed_mbps = 0;
};

struct VideoStandardDef {
    const char* name;
    const char* category;
    uint32_t width;
    uint32_t height;
    uint32_t fps_num;
    uint32_t fps_den;
    bool interlaced;
    bool psf;
    const char* colorimetry;
};

inline const std::vector<VideoStandardDef>& get_video_standards() {
    static const std::vector<VideoStandardDef> kStandards = {
        // SD Video Standards
        {"525i59.94",  "SD",  720,  486,  30000, 1001, true,  false, "BT601-5"},
        {"625i50",     "SD",  720,  576,  25,    1,    true,  false, "BT601-5"},
        // HD Video Standards - 720p
        {"720p50",     "HD",  1280, 720,  50,    1,    false, false, "BT709"},
        {"720p59.94",  "HD",  1280, 720,  60000, 1001, false, false, "BT709"},
        {"720p60",     "HD",  1280, 720,  60,    1,    false, false, "BT709"},
        // HD Video Standards - 1080i
        {"1080i50",    "HD",  1920, 1080, 25,    1,    true,  false, "BT709"},
        {"1080i59.94", "HD",  1920, 1080, 30000, 1001, true,  false, "BT709"},
        {"1080i60",    "HD",  1920, 1080, 30,    1,    true,  false, "BT709"},
        // HD Video Standards - 1080p
        {"1080p23.98", "HD",  1920, 1080, 24000, 1001, false, false, "BT709"},
        {"1080p24",    "HD",  1920, 1080, 24,    1,    false, false, "BT709"},
        {"1080p25",    "HD",  1920, 1080, 25,    1,    false, false, "BT709"},
        {"1080p29.97", "HD",  1920, 1080, 30000, 1001, false, false, "BT709"},
        {"1080p30",    "HD",  1920, 1080, 30,    1,    false, false, "BT709"},
        {"1080p47.95", "HD",  1920, 1080, 48000, 1001, false, false, "BT709"},
        {"1080p48",    "HD",  1920, 1080, 48,    1,    false, false, "BT709"},
        {"1080p50",    "HD",  1920, 1080, 50,    1,    false, false, "BT709"},
        {"1080p59.94", "HD",  1920, 1080, 60000, 1001, false, false, "BT709"},
        {"1080p60",    "HD",  1920, 1080, 60,    1,    false, false, "BT709"},
        // HD Video Standards - 1080PsF
        {"1080PsF25",    "HD", 1920, 1080, 25,    1,    true, true, "BT709"},
        {"1080PsF29.97", "HD", 1920, 1080, 30000, 1001, true, true, "BT709"},
        {"1080PsF30",    "HD", 1920, 1080, 30,    1,    true, true, "BT709"},
        // Ultra HD (4K) Video Standards
        {"2160p23.98", "UHD", 3840, 2160, 24000, 1001, false, false, "BT709"},
        {"2160p24",    "UHD", 3840, 2160, 24,    1,    false, false, "BT709"},
        {"2160p25",    "UHD", 3840, 2160, 25,    1,    false, false, "BT709"},
        {"2160p29.97", "UHD", 3840, 2160, 30000, 1001, false, false, "BT709"},
        {"2160p30",    "UHD", 3840, 2160, 30,    1,    false, false, "BT709"},
        {"2160p47.95", "UHD", 3840, 2160, 48000, 1001, false, false, "BT709"},
        {"2160p48",    "UHD", 3840, 2160, 48,    1,    false, false, "BT709"},
        {"2160p50",    "UHD", 3840, 2160, 50,    1,    false, false, "BT709"},
        {"2160p59.94", "UHD", 3840, 2160, 60000, 1001, false, false, "BT709"},
        {"2160p60",    "UHD", 3840, 2160, 60,    1,    false, false, "BT709"},
        // Lab / Low-bandwidth test
        {"360p25",     "LAB", 640,  360,  25,    1,    false, false, "BT709"},
    };
    return kStandards;
}

inline bool iequals_str(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

struct Config {
    // Mode
    bool audio_only = false;

    // Video format
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps_num = 60000;
    uint32_t fps_den = 1001;
    bool interlaced = false;
    bool psf = false;
    std::string colorimetry = "BT709"; // BT601-5, BT709, BT2020
    std::string tcs = "SDR";           // SDR, HLG, PQ
    uint32_t bit_depth = 10;           // 8 or 10 (YCbCr-4:2:2)
    VideoCodecType codec = VideoCodecType::Raw;
    uint32_t max_payload = 1280;       // safe under 1500 MTU
    TrafficShapingType tp_mode = TrafficShapingType::Narrow;
    bool vblank_gap = true;            // ST 2110-21 gapped pacing
    double active_window_ratio = 0.92;
    uint32_t tx_threads = 1;           // Video TX worker threads (1 = sequential, 2..8 = parallel row slices)
    bool use_rio = true;               // Use Winsock Registered I/O (RIO) batched ring-buffer sends when available

    // Video network - Primary (Leg A / Red)
    std::string local_ip = "0.0.0.0";
    std::string video_dest_ip = "239.20.0.10";
    uint16_t video_port = 5004;
    uint8_t video_pt = 96;
    uint32_t video_ssrc = 0x21102001;

    // Audio (ST 2110-30 Levels A / B / C)
    bool audio_enabled = true;
    uint32_t audio_sample_rate = 48000;
    uint32_t audio_channels = 2; // 1, 2, 4, 8, 16, 32, 64 (Level C = up to 64ch @ 0.125ms)
    double audio_ptime_ms = 1.0; // 1.0 (Level A) or 0.125 (Level B/C)
    std::string audio_dest_ip = "239.30.0.10";
    uint16_t audio_port = 5006;
    uint8_t audio_pt = 97;
    uint32_t audio_ssrc = 0x21103001;

    // Ancillary Data (ST 2110-40 / RFC 8331)
    bool anc_enabled = false;
    std::string anc_dest_ip = "239.40.0.10";
    uint16_t anc_port = 5008;
    uint8_t anc_pt = 100;
    uint32_t anc_ssrc = 0x21104001;
    bool anc_timecode = true;   // RP 188 / ST 12M-2 (DID=0x60, SDID=0x60)
    bool anc_captions = true;   // EIA-708 CDP (DID=0x61, SDID=0x01)
    bool anc_hdr_meta = true;   // HDR static metadata (DID=0x51, SDID=0x01) + VPID ST 352

    // ST 2022-7 Seamless Redundancy - Secondary (Leg B / Blue)
    bool st2022_7_enabled = false;
    std::string local_ip_b = "0.0.0.0";
    std::string video_dest_ip_b = "239.20.1.10";
    uint16_t video_port_b = 5004;
    std::string audio_dest_ip_b = "239.30.1.10";
    uint16_t audio_port_b = 5006;
    std::string anc_dest_ip_b = "239.40.1.10";
    uint16_t anc_port_b = 5008;

    // IEEE 1588-2008 PTP v2 / ST 2059-1 / ST 2059-2
    bool ptp_enabled = true;
    uint8_t ptp_domain = 127; // ST 2059-2 default domain

    // IPMX (VSF TR-10): RTCP Sender Reports on RTP port + 1, non-PTP timing recovery, a=rtcp:<port+1>
    bool ipmx_enabled = false;
    uint32_t rtcp_interval_ms = 200;

    // Network options
    int ttl = 64;
    bool multicast_loop = true;
    bool enable_dscp = true;
    uint8_t video_dscp = 0x88; // AF41 (34 << 2)
    uint8_t audio_dscp = 0xB8; // EF   (46 << 2)
    uint8_t anc_dscp   = 0x68; // AF31 (26 << 2)
    int sndbuf_bytes = 16 * 1024 * 1024;

    // Sources
    VideoSourceType video_source = VideoSourceType::Pattern;
    AudioSourceType audio_source = AudioSourceType::Tone;
    std::string pattern_label = "WIN2110 OUT";
    int monitor_index = 0;
    bool capture_cursor = true;
    std::string video_pipe_name = R"(\\.\pipe\win2110_video)";
    std::string audio_pipe_name = R"(\\.\pipe\win2110_audio)";
    double audio_gain_db = 0.0;
    bool audio_mute = false;
    std::string audio_map_csv;
    PipePixelFormat pipe_pixfmt = PipePixelFormat::UYVY;
    bool pipe_use_stdin = false;

    // Output / Control
    std::string sdp_path = "win2110_out.sdp";
    std::string session_name = "Win2110 Output";
    bool json_status = false;
    uint32_t duration_seconds = 0; // 0 = run until stopped
    uint32_t status_interval_ms = 500;
    bool list_nics = false;
    bool list_monitors = false;
    bool list_standards = false;
    bool print_sdp = false;

    double fps() const {
        return static_cast<double>(fps_num) / static_cast<double>(fps_den);
    }

    std::string exact_framerate_sdp() const {
        if (fps_den == 1) {
            return std::to_string(fps_num);
        }
        return std::to_string(fps_num) + "/" + std::to_string(fps_den);
    }

    std::string tp_sdp_string() const {
        switch (tp_mode) {
            case TrafficShapingType::Narrow:       return "2110TPN";
            case TrafficShapingType::NarrowLinear: return "2110TPNL";
            case TrafficShapingType::Wide:         return "2110TPW";
        }
        return "2110TPN";
    }

    // Payload bytes per scanline (YCbCr 4:2:2)
    // Note: Blackmagic IP10 10:8 compresses 10-bit samples -> 8-bit symbols (4 bytes per 2-pixel pgroup!)
    uint32_t line_bytes() const {
        uint32_t pgroups = width / 2;
        uint32_t pg_bytes = (codec == VideoCodecType::IP10) ? 4u : (bit_depth == 10 ? 5u : 4u);
        return pgroups * pg_bytes;
    }

    uint32_t optimal_packet_payload() const {
        const uint32_t pg_bytes = (codec == VideoCodecType::IP10) ? 4u : ((bit_depth == 10) ? 5u : 4u);
        const uint32_t lb = line_bytes();
        const uint32_t safe_max = std::min<uint32_t>(max_payload, 1420u);
        uint32_t pkts_per_line = (lb + safe_max - 1) / safe_max;
        if (pkts_per_line == 0) pkts_per_line = 1;
        uint32_t pgroups_per_line = width / 2;
        uint32_t target_pgroups = (pgroups_per_line + pkts_per_line - 1) / pkts_per_line;
        uint32_t bytes = target_pgroups * pg_bytes;
        if (bytes > safe_max) {
            bytes = (safe_max / pg_bytes) * pg_bytes;
        }
        return std::max<uint32_t>(pg_bytes, bytes);
    }

    uint32_t audio_samples_per_packet() const {
        double spp = static_cast<double>(audio_sample_rate) * (audio_ptime_ms / 1000.0);
        return std::max<uint32_t>(1u, static_cast<uint32_t>(std::llround(spp)));
    }

    double estimated_video_mbps() const {
        if (audio_only) return 0.0;
        double lb = static_cast<double>(line_bytes());
        double pkt_payload = static_cast<double>(optimal_packet_payload());
        double pkts_per_line = std::ceil(lb / pkt_payload);
        double wire_per_frame = lb * height + pkts_per_line * height * (20 + 8 + 12 + 8 + 18);
        return (wire_per_frame * 8.0 * fps()) / 1e6;
    }

    double estimated_audio_mbps() const {
        if (!audio_enabled) return 0.0;
        double spp = static_cast<double>(audio_samples_per_packet());
        double pps = static_cast<double>(audio_sample_rate) / spp;
        double wire_per_pkt = spp * audio_channels * 3.0 + (20 + 8 + 12 + 18);
        return (wire_per_pkt * 8.0 * pps) / 1e6;
    }

    double estimated_anc_mbps() const {
        if (!anc_enabled || audio_only) return 0.0;
        double pkts_per_frame = interlaced ? 2.0 : 1.0;
        return (pkts_per_frame * 260.0 * 8.0 * fps()) / 1e6;
    }

    bool apply_standard(const std::string& std_name) {
        for (const auto& s : get_video_standards()) {
            if (iequals_str(std_name, s.name)) {
                width = s.width;
                height = s.height;
                fps_num = s.fps_num;
                fps_den = s.fps_den;
                interlaced = s.interlaced;
                psf = s.psf;
                colorimetry = s.colorimetry;
                return true;
            }
        }
        return false;
    }
};

inline bool parse_fps_preset(const std::string& s, uint32_t& num, uint32_t& den) {
    if (s == "60") { num = 60; den = 1; return true; }
    if (s == "59.94" || s == "60000/1001") { num = 60000; den = 1001; return true; }
    if (s == "50") { num = 50; den = 1; return true; }
    if (s == "48") { num = 48; den = 1; return true; }
    if (s == "47.95" || s == "47.952" || s == "48000/1001") { num = 48000; den = 1001; return true; }
    if (s == "30") { num = 30; den = 1; return true; }
    if (s == "29.97" || s == "30000/1001") { num = 30000; den = 1001; return true; }
    if (s == "25") { num = 25; den = 1; return true; }
    if (s == "24") { num = 24; den = 1; return true; }
    if (s == "23.976" || s == "23.98" || s == "24000/1001") { num = 24000; den = 1001; return true; }
    auto slash = s.find('/');
    if (slash != std::string::npos) {
        num = static_cast<uint32_t>(std::stoul(s.substr(0, slash)));
        den = static_cast<uint32_t>(std::stoul(s.substr(slash + 1)));
        return num > 0 && den > 0;
    }
    double val = std::stod(s);
    if (val > 0) {
        num = static_cast<uint32_t>(std::llround(val * 1000.0));
        den = 1000;
        return true;
    }
    return false;
}

inline bool is_multicast_ip(const std::string& ip) {
    struct in_addr addr {};
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    uint32_t host = ntohl(addr.s_addr);
    return (host >= 0xE0000000u && host <= 0xEFFFFFFFu);
}

inline std::vector<NicInfo> enumerate_nics() {
    std::vector<NicInfo> result;
    ULONG buf_len = 15000;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    DWORD ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return result;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        std::string mac;
        if (a->PhysicalAddressLength == 6) {
            char m[32];
            std::snprintf(m, sizeof(m), "%02x-%02x-%02x-%02x-%02x-%02x",
                          a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
                          a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
            mac = m;
        }

        auto w2u = [](const wchar_t* ws) -> std::string {
            if (!ws) return "";
            int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
            if (n <= 1) return "";
            std::string s(n - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), n, nullptr, nullptr);
            return s;
        };

        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            char ipstr[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &sin->sin_addr, ipstr, sizeof(ipstr));
            NicInfo info;
            info.name = w2u(a->FriendlyName);
            info.description = w2u(a->Description);
            info.ip = ipstr;
            info.mac = mac;
            info.link_speed_mbps = a->TransmitLinkSpeed / 1000000ULL;
            result.push_back(std::move(info));
        }
    }
    return result;
}

inline std::string find_mac_for_ip(const std::string& ip) {
    if (ip == "0.0.0.0" || ip == "127.0.0.1") return "";
    for (const auto& nic : enumerate_nics()) {
        if (nic.ip == ip) return nic.mac;
    }
    return "";
}

inline std::string generate_sdp(const Config& cfg,
                                const std::string& resolved_src_ip,
                                const std::string& resolved_src_ip_b = "",
                                const std::string& ptp_gmid = "",
                                bool ptp_locked = false) {
    std::ostringstream os;
    std::string origin_ip = resolved_src_ip.empty() ? "127.0.0.1" : resolved_src_ip;
    std::string origin_ip_b = resolved_src_ip_b.empty() ? origin_ip : resolved_src_ip_b;
    std::string mac = find_mac_for_ip(origin_ip);

    std::string refclk;
    if (ptp_locked && !ptp_gmid.empty()) {
        refclk = "a=ts-refclk:ptp=IEEE1588-2008:" + ptp_gmid + ":" + std::to_string(cfg.ptp_domain);
    } else if (!mac.empty()) {
        refclk = "a=ts-refclk:localmac=" + mac;
    } else {
        refclk = "a=ts-refclk:local";
    }

    auto write_conn_and_filter = [&](const std::string& dst_ip, const std::string& src_ip) {
        if (is_multicast_ip(dst_ip)) {
            os << "c=IN IP4 " << dst_ip << "/" << cfg.ttl << "\r\n";
            if (src_ip != "0.0.0.0" && src_ip != "127.0.0.1") {
                os << "a=source-filter: incl IN IP4 " << dst_ip << " " << src_ip << "\r\n";
            }
        } else {
            os << "c=IN IP4 " << dst_ip << "\r\n";
        }
    };

    os << "v=0\r\n";
    os << "o=- 21100001 21100001 IN IP4 " << origin_ip << "\r\n";
    os << "s=" << cfg.session_name << "\r\n";
    os << "t=0 0\r\n";

    // ST 2022-7 DUP grouping lines
    if (cfg.st2022_7_enabled) {
        if (!cfg.audio_only) os << "a=group:DUP VID_A VID_B\r\n";
        if (cfg.audio_enabled) os << "a=group:DUP AUD_A AUD_B\r\n";
        if (cfg.anc_enabled && !cfg.audio_only) os << "a=group:DUP ANC_A ANC_B\r\n";
    }

    // Video (ST 2110-20)
    if (!cfg.audio_only) {
        auto write_video_m = [&](const std::string& dst_ip, uint16_t port, const std::string& src_ip, const char* mid) {
            os << "m=video " << port << " RTP/AVP " << static_cast<int>(cfg.video_pt) << "\r\n";
            write_conn_and_filter(dst_ip, src_ip);
            if (cfg.codec == VideoCodecType::IP10) {
                // Exact Blackmagic IP10 v1.1 SDP (ST 2110-22:2022, ATEM example format)
                os << "a=rtpmap:" << static_cast<int>(cfg.video_pt) << " vnd.blackmagic-design.ip10/90000\r\n";
                os << "a=fmtp:" << static_cast<int>(cfg.video_pt)
                   << " sampling=YCbCr-4:2:2; depth=10"
                   << "; width=" << cfg.width
                   << "; height=" << cfg.height
                   << "; exactframerate=" << cfg.exact_framerate_sdp();
                if (cfg.interlaced) os << "; interlace";
                if (cfg.psf) os << "; segmented";
                os << "; colorimetry=" << cfg.colorimetry
                   << "; SSN=ST2110-22:2022; TP=" << cfg.tp_sdp_string()
                   << "; scheme=10:8;\r\n";
            } else {
                os << "a=rtpmap:" << static_cast<int>(cfg.video_pt) << " raw/90000\r\n";
                os << "a=fmtp:" << static_cast<int>(cfg.video_pt)
                   << " sampling=YCbCr-4:2:2; width=" << cfg.width
                   << "; height=" << cfg.height
                   << "; exactframerate=" << cfg.exact_framerate_sdp()
                   << "; depth=" << cfg.bit_depth;
                if (cfg.interlaced) os << "; interlace";
                if (cfg.psf) os << "; segmented";
                os << "; TCS=" << cfg.tcs
                   << "; colorimetry=" << cfg.colorimetry
                   << "; PM=2110GPM; SSN=ST2110-20:2017; TP=" << cfg.tp_sdp_string() << ";\r\n";
            }
            os << refclk << "\r\n";
            os << "a=mediaclk:direct=0\r\n";
            if (cfg.ipmx_enabled) {
                os << "a=rtcp:" << (port + 1) << "\r\n";
            }
            os << "a=mid:" << mid << "\r\n";
        };

        write_video_m(cfg.video_dest_ip, cfg.video_port, origin_ip, cfg.st2022_7_enabled ? "VID_A" : "VID");
        if (cfg.st2022_7_enabled) {
            write_video_m(cfg.video_dest_ip_b, cfg.video_port_b, origin_ip_b, "VID_B");
        }
    }

    // Audio (ST 2110-30 / AES67 Levels A, B, C)
    if (cfg.audio_enabled) {
        auto write_audio_m = [&](const std::string& dst_ip, uint16_t port, const std::string& src_ip, const char* mid) {
            os << "m=audio " << port << " RTP/AVP " << static_cast<int>(cfg.audio_pt) << "\r\n";
            write_conn_and_filter(dst_ip, src_ip);
            os << "a=rtpmap:" << static_cast<int>(cfg.audio_pt)
               << " L24/" << cfg.audio_sample_rate << "/" << cfg.audio_channels << "\r\n";
            if (cfg.audio_ptime_ms < 0.5) {
                os << "a=ptime:0.125\r\n";
                os << "a=maxptime:0.125\r\n";
            } else {
                os << "a=ptime:1\r\n";
                os << "a=maxptime:1\r\n";
            }
            os << refclk << "\r\n";
            os << "a=mediaclk:direct=0\r\n";
            if (cfg.ipmx_enabled) {
                os << "a=rtcp:" << (port + 1) << "\r\n";
            }
            os << "a=mid:" << mid << "\r\n";
        };

        write_audio_m(cfg.audio_dest_ip, cfg.audio_port, origin_ip, cfg.st2022_7_enabled ? "AUD_A" : "AUD");
        if (cfg.st2022_7_enabled) {
            write_audio_m(cfg.audio_dest_ip_b, cfg.audio_port_b, origin_ip_b, "AUD_B");
        }
    }

    // Ancillary Data (ST 2110-40 / RFC 8331)
    if (cfg.anc_enabled && !cfg.audio_only) {
        std::string dids;
        if (cfg.anc_timecode) dids += "DID_SDID={0x60,0x60}; ";
        if (cfg.anc_captions) dids += "DID_SDID={0x61,0x01}; ";
        if (cfg.anc_hdr_meta) dids += "DID_SDID={0x41,0x01}; DID_SDID={0x51,0x01}; ";

        auto write_anc_m = [&](const std::string& dst_ip, uint16_t port, const std::string& src_ip, const char* mid) {
            os << "m=video " << port << " RTP/AVP " << static_cast<int>(cfg.anc_pt) << "\r\n";
            write_conn_and_filter(dst_ip, src_ip);
            os << "a=rtpmap:" << static_cast<int>(cfg.anc_pt) << " smpte291/90000\r\n";
            os << "a=fmtp:" << static_cast<int>(cfg.anc_pt) << " " << dids << "SSN=ST2110-40:2018\r\n";
            os << refclk << "\r\n";
            os << "a=mediaclk:direct=0\r\n";
            if (cfg.ipmx_enabled) {
                os << "a=rtcp:" << (port + 1) << "\r\n";
            }
            os << "a=mid:" << mid << "\r\n";
        };

        write_anc_m(cfg.anc_dest_ip, cfg.anc_port, origin_ip, cfg.st2022_7_enabled ? "ANC_A" : "ANC");
        if (cfg.st2022_7_enabled) {
            write_anc_m(cfg.anc_dest_ip_b, cfg.anc_port_b, origin_ip_b, "ANC_B");
        }
    }

    return os.str();
}

inline std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\r') out += "\\r";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

} // namespace win2110
