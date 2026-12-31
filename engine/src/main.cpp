#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <memory>

#include <windows.h>
#include <mmsystem.h>

#include "config.hpp"
#include "rtp_socket.hpp"
#include "color_convert.hpp"
#include "ip10_codec.hpp"
#include "st2110_ptp.hpp"
#include "rtcp_sender.hpp"
#include "st2110_video.hpp"
#include "st2110_audio.hpp"
#include "st2110_anc.hpp"
#include "sources/pattern_source.hpp"
#include "sources/screen_source.hpp"
#include "sources/pipe_source.hpp"
#include "sources/wasapi_audio.hpp"

using namespace win2110;

static std::atomic<bool> g_stop {false};

static BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        g_stop.store(true);
        return TRUE;
    }
    return FALSE;
}

static void print_usage() {
    std::cout
        << "Win2110 Out - Software SMPTE ST 2110 Output Device for Windows\n\n"
        << "Discovery:\n"
        << "  --list-nics                 List active IPv4 NICs\n"
        << "  --list-monitors             List desktop monitors for screen capture\n"
        << "  --list-standards            List SD / HD / UHD video standards\n"
        << "  --print-sdp                 Print generated SDP and exit\n\n"
        << "Mode & Video format:\n"
        << "  --audio-only                Disable video/anc and transmit ST 2110-30 audio only\n"
        << "  --standard <name>           Preset (e.g. 525i59.94, 625i50, 720p59.94, 1080i59.94, 1080p59.94, 1080PsF29.97, 2160p59.94, 2160p60)\n"
        << "  --width <px>                Frame width (even)\n"
        << "  --height <px>               Frame height\n"
        << "  --fps <rate>                23.98, 24, 25, 29.97, 30, 47.95, 48, 50, 59.94, 60, or num/den\n"
        << "  --interlaced                Interlaced 2-field scanning (F=0/1)\n"
        << "  --psf                       Progressive segmented frame (PsF)\n"
        << "  --colorimetry <val>         BT601-5 | BT709 | BT2020\n"
        << "  --tcs <val>                 SDR | HLG | PQ\n"
        << "  --depth <8|10>              Bit depth for YCbCr-4:2:2 (default: 10)\n"
        << "  --codec <raw|ip10>          Video codec: raw (ST 2110-20) | ip10 (Blackmagic IP10 10:8, ST 2110-22)\n"
        << "  --tp-mode <N|NL|W>          ST 2110-21 sender type (default: N)\n"
        << "  --tx-threads <1..8>         Parallel video TX worker threads (default: 1)\n"
        << "  --no-rio                    Disable Winsock Registered I/O (fall back to send())\n"
        << "  --max-payload <bytes>       Max RTP payload bytes (default: 1280, max 1420)\n"
        << "  --no-vblank-gap             Spread packets across 100% of frame period\n\n"
        << "Sources:\n"
        << "  --video-source <mode>       pattern | screen | pipe\n"
        << "  --label <text>              Overlay text for test pattern\n"
        << "  --monitor <idx>             Monitor index for screen capture\n"
        << "  --video-pipe <path>         Named pipe path\n"
        << "  --pipe-format <uyvy|bgra>   Raw pixel format for pipe/stdin\n"
        << "  --pipe-stdin                Read raw video frames from stdin\n\n"
        << "Audio (ST 2110-30 Levels A/B/C, 48kHz L24):\n"
        << "  --no-audio                  Disable audio stream\n"
        << "  --audio-source <mode>       tone | loopback | pipe | silence\n"
        << "  --audio-channels <n>        1, 2, 4, 8, 16, 32, or 64 (Level C = up to 64ch @ 0.125ms)\n"
        << "  --audio-ptime <ms>          1 (Level A) or 0.125 (Level B/C)\n"
        << "  --audio-pipe <path>         Named pipe path\n"
        << "  --audio-gain-db <db>        Master audio gain in dB (-60..+12, default: 0)\n"
        << "  --audio-mute                Start audio muted\n"
        << "  --audio-map <csv>           0-based input->output channel map (e.g. 1,0 swaps L/R; -1 mutes)\n\n"
        << "Ancillary (ST 2110-40 / RFC 8331):\n"
        << "  --anc                       Enable ST 2110-40 ancillary stream\n"
        << "  --anc-ip <ip>               Ancillary destination IP (default: 239.40.0.10)\n"
        << "  --anc-port <port>           Ancillary UDP port (default: 5008)\n"
        << "  --anc-pt <pt>               Ancillary payload type (default: 100)\n"
        << "  --no-anc-tc                 Disable RP 188 / ST 12M-2 timecode\n"
        << "  --no-anc-cc                 Disable EIA-708 CDP closed captions\n"
        << "  --no-anc-hdr                Disable HDR static metadata / ST 352 VPID\n\n"
        << "ST 2022-7 Redundancy (Leg B / Blue):\n"
        << "  --st2022-7                  Enable dual-leg seamless redundant output\n"
        << "  --local-ip-b <ip>           Secondary NIC IP\n"
        << "  --video-ip-b <ip>           Secondary video dest IP (default: 239.20.1.10)\n"
        << "  --video-port-b <port>       Secondary video port (default: 5004)\n"
        << "  --audio-ip-b <ip>           Secondary audio dest IP (default: 239.30.1.10)\n"
        << "  --audio-port-b <port>       Secondary audio port (default: 5006)\n"
        << "  --anc-ip-b <ip>             Secondary ancillary dest IP (default: 239.40.1.10)\n"
        << "  --anc-port-b <port>         Secondary ancillary port (default: 5008)\n\n"
        << "PTP v2 (IEEE 1588-2008 / ST 2059-1/2):\n"
        << "  --ptp-domain <0..127>       PTP domain number (default: 127)\n"
        << "  --no-ptp                    Disable software PTP follower\n\n"
        << "IPMX (VSF TR-10):\n"
        << "  --ipmx                      Enable IPMX mode (RTCP SR+SDES on RTP port+1 for non-PTP timing recovery)\n\n"
        << "Primary Network & Control:\n"
        << "  --local-ip <ip>             Primary NIC IP\n"
        << "  --video-ip <ip>             Primary video dest IP (default: 239.20.0.10)\n"
        << "  --video-port <port>         Primary video UDP port (default: 5004)\n"
        << "  --video-pt <pt>             Video RTP payload type (default: 96)\n"
        << "  --audio-ip <ip>             Primary audio dest IP (default: 239.30.0.10)\n"
        << "  --audio-port <port>         Primary audio UDP port (default: 5006)\n"
        << "  --audio-pt <pt>             Audio RTP payload type (default: 97)\n"
        << "  --ttl <1..255>              Multicast/IP TTL (default: 64)\n"
        << "  --no-loop                   Disable multicast loopback\n"
        << "  --no-dscp                   Disable DSCP/TOS marking\n"
        << "  --sdp <path>                Write SDP file\n"
        << "  --session <name>            SDP session name\n"
        << "  --duration <sec>            Auto-stop after N seconds\n"
        << "  --json-status               Emit JSON telemetry lines\n";
}

static uint32_t parse_u32_auto(const std::string& s) {
    return static_cast<uint32_t>(std::stoul(s, nullptr, 0));
}

static bool parse_args(int argc, char** argv, Config& cfg, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* opt) -> const char* {
            if (i + 1 >= argc) {
                err = std::string("Missing value for ") + opt;
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "--help" || a == "-h") { print_usage(); exit(0); }
        else if (a == "--list-nics") cfg.list_nics = true;
        else if (a == "--list-monitors") cfg.list_monitors = true;
        else if (a == "--list-standards") cfg.list_standards = true;
        else if (a == "--print-sdp") cfg.print_sdp = true;
        else if (a == "--json-status") cfg.json_status = true;
        else if (a == "--audio-only") cfg.audio_only = true;
        else if (a == "--no-audio") cfg.audio_enabled = false;
        else if (a == "--interlaced") cfg.interlaced = true;
        else if (a == "--psf") { cfg.psf = true; cfg.interlaced = true; }
        else if (a == "--no-vblank-gap") cfg.vblank_gap = false;
        else if (a == "--no-loop") cfg.multicast_loop = false;
        else if (a == "--no-dscp") cfg.enable_dscp = false;
        else if (a == "--pipe-stdin") cfg.pipe_use_stdin = true;
        else if (a == "--anc") cfg.anc_enabled = true;
        else if (a == "--no-anc-tc") cfg.anc_timecode = false;
        else if (a == "--no-anc-cc") cfg.anc_captions = false;
        else if (a == "--no-anc-hdr") cfg.anc_hdr_meta = false;
        else if (a == "--st2022-7") cfg.st2022_7_enabled = true;
        else if (a == "--no-ptp") cfg.ptp_enabled = false;
        else if (a == "--no-rio") cfg.use_rio = false;
        else if (a == "--ipmx") cfg.ipmx_enabled = true;
        else if (a == "--standard") {
            const char* v = need("--standard"); if (!v) return false;
            if (!cfg.apply_standard(v)) { err = std::string("Unknown --standard: ") + v; return false; }
        }
        else if (a == "--width") { const char* v = need("--width"); if (!v) return false; cfg.width = parse_u32_auto(v); }
        else if (a == "--height") { const char* v = need("--height"); if (!v) return false; cfg.height = parse_u32_auto(v); }
        else if (a == "--fps") {
            const char* v = need("--fps"); if (!v) return false;
            if (!parse_fps_preset(v, cfg.fps_num, cfg.fps_den)) { err = "Invalid --fps value"; return false; }
        }
        else if (a == "--colorimetry") { const char* v = need("--colorimetry"); if (!v) return false; cfg.colorimetry = v; }
        else if (a == "--tcs") { const char* v = need("--tcs"); if (!v) return false; cfg.tcs = v; }
        else if (a == "--depth") {
            const char* v = need("--depth"); if (!v) return false;
            cfg.bit_depth = parse_u32_auto(v);
            if (cfg.bit_depth != 8 && cfg.bit_depth != 10) { err = "--depth must be 8 or 10"; return false; }
        }
        else if (a == "--codec") {
            const char* v = need("--codec"); if (!v) return false;
            std::string s = v;
            if (iequals_str(s, "raw") || iequals_str(s, "st2110-20")) cfg.codec = VideoCodecType::Raw;
            else if (iequals_str(s, "ip10") || iequals_str(s, "bmip10")) cfg.codec = VideoCodecType::IP10;
            else { err = "Invalid --codec (raw|ip10)"; return false; }
        }
        else if (a == "--tp-mode") {
            const char* v = need("--tp-mode"); if (!v) return false;
            std::string s = v;
            if (iequals_str(s, "N") || iequals_str(s, "2110TPN") || iequals_str(s, "narrow")) cfg.tp_mode = TrafficShapingType::Narrow;
            else if (iequals_str(s, "NL") || iequals_str(s, "2110TPNL")) cfg.tp_mode = TrafficShapingType::NarrowLinear;
            else if (iequals_str(s, "W") || iequals_str(s, "2110TPW") || iequals_str(s, "wide")) cfg.tp_mode = TrafficShapingType::Wide;
            else { err = "Invalid --tp-mode (N|NL|W)"; return false; }
        }
        else if (a == "--max-payload") { const char* v = need("--max-payload"); if (!v) return false; cfg.max_payload = parse_u32_auto(v); }
        else if (a == "--tx-threads") { const char* v = need("--tx-threads"); if (!v) return false; cfg.tx_threads = std::clamp<uint32_t>(parse_u32_auto(v), 1u, 8u); }
        else if (a == "--video-source") {
            const char* v = need("--video-source"); if (!v) return false;
            std::string s = v;
            if (s == "pattern") cfg.video_source = VideoSourceType::Pattern;
            else if (s == "screen") cfg.video_source = VideoSourceType::Screen;
            else if (s == "pipe") cfg.video_source = VideoSourceType::Pipe;
            else { err = "Invalid --video-source (pattern|screen|pipe)"; return false; }
        }
        else if (a == "--label") { const char* v = need("--label"); if (!v) return false; cfg.pattern_label = v; }
        else if (a == "--monitor") { const char* v = need("--monitor"); if (!v) return false; cfg.monitor_index = std::stoi(v); }
        else if (a == "--video-pipe") { const char* v = need("--video-pipe"); if (!v) return false; cfg.video_pipe_name = v; }
        else if (a == "--pipe-format") {
            const char* v = need("--pipe-format"); if (!v) return false;
            std::string s = v;
            if (s == "uyvy") cfg.pipe_pixfmt = PipePixelFormat::UYVY;
            else if (s == "bgra") cfg.pipe_pixfmt = PipePixelFormat::BGRA;
            else { err = "Invalid --pipe-format (uyvy|bgra)"; return false; }
        }
        else if (a == "--audio-source") {
            const char* v = need("--audio-source"); if (!v) return false;
            std::string s = v;
            if (s == "tone") cfg.audio_source = AudioSourceType::Tone;
            else if (s == "loopback") cfg.audio_source = AudioSourceType::Loopback;
            else if (s == "pipe") cfg.audio_source = AudioSourceType::Pipe;
            else if (s == "silence") cfg.audio_source = AudioSourceType::Silence;
            else { err = "Invalid --audio-source"; return false; }
        }
        else if (a == "--audio-channels") { const char* v = need("--audio-channels"); if (!v) return false; cfg.audio_channels = parse_u32_auto(v); }
        else if (a == "--audio-ptime") { const char* v = need("--audio-ptime"); if (!v) return false; cfg.audio_ptime_ms = std::stod(v); }
        else if (a == "--audio-pipe") { const char* v = need("--audio-pipe"); if (!v) return false; cfg.audio_pipe_name = v; }
        else if (a == "--audio-gain-db") { const char* v = need("--audio-gain-db"); if (!v) return false; cfg.audio_gain_db = std::clamp(std::stod(v), -60.0, 12.0); }
        else if (a == "--audio-mute") cfg.audio_mute = true;
        else if (a == "--audio-map") { const char* v = need("--audio-map"); if (!v) return false; cfg.audio_map_csv = v; }
        else if (a == "--local-ip") { const char* v = need("--local-ip"); if (!v) return false; cfg.local_ip = v; }
        else if (a == "--video-ip") { const char* v = need("--video-ip"); if (!v) return false; cfg.video_dest_ip = v; }
        else if (a == "--video-port") { const char* v = need("--video-port"); if (!v) return false; cfg.video_port = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--video-pt") { const char* v = need("--video-pt"); if (!v) return false; cfg.video_pt = static_cast<uint8_t>(parse_u32_auto(v)); }
        else if (a == "--video-ssrc") { const char* v = need("--video-ssrc"); if (!v) return false; cfg.video_ssrc = parse_u32_auto(v); }
        else if (a == "--audio-ip") { const char* v = need("--audio-ip"); if (!v) return false; cfg.audio_dest_ip = v; }
        else if (a == "--audio-port") { const char* v = need("--audio-port"); if (!v) return false; cfg.audio_port = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--audio-pt") { const char* v = need("--audio-pt"); if (!v) return false; cfg.audio_pt = static_cast<uint8_t>(parse_u32_auto(v)); }
        else if (a == "--audio-ssrc") { const char* v = need("--audio-ssrc"); if (!v) return false; cfg.audio_ssrc = parse_u32_auto(v); }
        else if (a == "--anc-ip") { const char* v = need("--anc-ip"); if (!v) return false; cfg.anc_dest_ip = v; }
        else if (a == "--anc-port") { const char* v = need("--anc-port"); if (!v) return false; cfg.anc_port = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--anc-pt") { const char* v = need("--anc-pt"); if (!v) return false; cfg.anc_pt = static_cast<uint8_t>(parse_u32_auto(v)); }
        else if (a == "--anc-ssrc") { const char* v = need("--anc-ssrc"); if (!v) return false; cfg.anc_ssrc = parse_u32_auto(v); }
        else if (a == "--local-ip-b") { const char* v = need("--local-ip-b"); if (!v) return false; cfg.local_ip_b = v; }
        else if (a == "--video-ip-b") { const char* v = need("--video-ip-b"); if (!v) return false; cfg.video_dest_ip_b = v; }
        else if (a == "--video-port-b") { const char* v = need("--video-port-b"); if (!v) return false; cfg.video_port_b = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--audio-ip-b") { const char* v = need("--audio-ip-b"); if (!v) return false; cfg.audio_dest_ip_b = v; }
        else if (a == "--audio-port-b") { const char* v = need("--audio-port-b"); if (!v) return false; cfg.audio_port_b = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--anc-ip-b") { const char* v = need("--anc-ip-b"); if (!v) return false; cfg.anc_dest_ip_b = v; }
        else if (a == "--anc-port-b") { const char* v = need("--anc-port-b"); if (!v) return false; cfg.anc_port_b = static_cast<uint16_t>(parse_u32_auto(v)); }
        else if (a == "--ptp-domain") { const char* v = need("--ptp-domain"); if (!v) return false; cfg.ptp_domain = static_cast<uint8_t>(parse_u32_auto(v)); }
        else if (a == "--ttl") { const char* v = need("--ttl"); if (!v) return false; cfg.ttl = std::stoi(v); }
        else if (a == "--sdp") { const char* v = need("--sdp"); if (!v) return false; cfg.sdp_path = v; }
        else if (a == "--session") { const char* v = need("--session"); if (!v) return false; cfg.session_name = v; }
        else if (a == "--duration") { const char* v = need("--duration"); if (!v) return false; cfg.duration_seconds = parse_u32_auto(v); }
        else {
            err = "Unknown option: " + a;
            return false;
        }
    }

    if (!cfg.audio_only && (cfg.width < 16 || cfg.height < 16 || (cfg.width % 2) != 0)) {
        err = "Width must be even and both dimensions >= 16";
        return false;
    }
    if (cfg.audio_only && !cfg.audio_enabled) {
        err = "--audio-only cannot be combined with --no-audio";
        return false;
    }
    if (cfg.audio_channels < 1 || cfg.audio_channels > 64) {
        err = "--audio-channels must be between 1 and 64";
        return false;
    }
    // Blackmagic IP10 10:8 compresses 10-bit YCbCr 4:2:2 samples into 8-bit symbols
    if (cfg.codec == VideoCodecType::IP10) {
        cfg.bit_depth = 10;
    }
    // Enforce ST 2110-30 packet payload sanity for Level C (64ch requires 0.125ms)
    if (cfg.audio_channels > 8 && cfg.audio_ptime_ms >= 0.5) {
        cfg.audio_ptime_ms = 0.125;
    }
    return true;
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Config cfg;
    std::string err;
    if (!parse_args(argc, argv, cfg, err)) {
        std::cerr << "Error: " << err << "\nUse --help for usage.\n";
        return 1;
    }

    if (cfg.list_nics) {
        auto nics = enumerate_nics();
        if (cfg.json_status) {
            std::cout << "[";
            for (size_t i = 0; i < nics.size(); ++i) {
                if (i) std::cout << ",";
                std::cout << "{\"name\":\"" << json_escape(nics[i].name)
                          << "\",\"description\":\"" << json_escape(nics[i].description)
                          << "\",\"ip\":\"" << json_escape(nics[i].ip)
                          << "\",\"mac\":\"" << json_escape(nics[i].mac)
                          << "\",\"speedMbps\":" << nics[i].link_speed_mbps << "}";
            }
            std::cout << "]\n";
        } else {
            for (const auto& n : nics) {
                std::cout << n.ip << "  |  " << n.link_speed_mbps << " Mbps  |  " << n.name
                          << " (" << n.description << ")\n";
            }
        }
        return 0;
    }

    if (cfg.list_monitors) {
        auto mons = enumerate_monitors();
        if (cfg.json_status) {
            std::cout << "[";
            for (size_t i = 0; i < mons.size(); ++i) {
                if (i) std::cout << ",";
                std::cout << "{\"index\":" << mons[i].index
                          << ",\"output\":\"" << json_escape(mons[i].output_name)
                          << "\",\"adapter\":\"" << json_escape(mons[i].adapter_name)
                          << "\",\"width\":" << mons[i].width
                          << ",\"height\":" << mons[i].height << "}";
            }
            std::cout << "]\n";
        } else {
            for (const auto& m : mons) {
                std::cout << "[" << m.index << "] " << m.output_name << " "
                          << m.width << "x" << m.height << " (" << m.adapter_name << ")\n";
            }
        }
        return 0;
    }

    if (cfg.list_standards) {
        for (const auto& s : get_video_standards()) {
            std::cout << s.category << "\t" << s.name << "\t"
                      << s.width << "x" << s.height << "\t"
                      << s.fps_num << "/" << s.fps_den
                      << (s.psf ? " PsF" : (s.interlaced ? " i" : " p"))
                      << "\t" << s.colorimetry << "\n";
        }
        return 0;
    }

    WinsockGuard wsa;

    if (cfg.print_sdp) {
        std::cout << generate_sdp(cfg, cfg.local_ip, cfg.st2022_7_enabled ? cfg.local_ip_b : "");
        return 0;
    }

    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    timeBeginPeriod(1);

    // Optional PTP v2 / ST 2059 follower
    std::unique_ptr<PtpFollower> ptp;
    if (cfg.ptp_enabled) {
        ptp = std::make_unique<PtpFollower>(cfg.ptp_domain, cfg.local_ip);
        ptp->start();
    }

    // Open sockets (Primary Leg A + optional ST 2022-7 Secondary Leg B)
    RtpSocket video_sock_a, video_sock_b;
    RtpSocket audio_sock_a, audio_sock_b;
    RtpSocket anc_sock_a, anc_sock_b;

    if (!cfg.audio_only) {
        video_sock_a.open(cfg.local_ip, cfg.video_dest_ip, cfg.video_port,
                          cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.video_dscp,
                          cfg.sndbuf_bytes, err);
        if (!video_sock_a.is_open()) {
            std::cerr << "Video socket A error: " << err << "\n";
            timeEndPeriod(1);
            return 1;
        }
        if (cfg.st2022_7_enabled) {
            video_sock_b.open(cfg.local_ip_b, cfg.video_dest_ip_b, cfg.video_port_b,
                              cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.video_dscp,
                              cfg.sndbuf_bytes, err);
            if (!video_sock_b.is_open()) {
                std::cerr << "Video socket B (ST 2022-7) error: " << err << "\n";
                timeEndPeriod(1);
                return 1;
            }
        }
    }

    if (cfg.audio_enabled) {
        audio_sock_a.open(cfg.local_ip, cfg.audio_dest_ip, cfg.audio_port,
                          cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.audio_dscp,
                          4 * 1024 * 1024, err);
        if (!audio_sock_a.is_open()) {
            std::cerr << "Audio socket A error: " << err << "\n";
            timeEndPeriod(1);
            return 1;
        }
        if (cfg.st2022_7_enabled) {
            audio_sock_b.open(cfg.local_ip_b, cfg.audio_dest_ip_b, cfg.audio_port_b,
                              cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.audio_dscp,
                              4 * 1024 * 1024, err);
            if (!audio_sock_b.is_open()) {
                std::cerr << "Audio socket B (ST 2022-7) error: " << err << "\n";
                timeEndPeriod(1);
                return 1;
            }
        }
    }

    if (cfg.anc_enabled && !cfg.audio_only) {
        anc_sock_a.open(cfg.local_ip, cfg.anc_dest_ip, cfg.anc_port,
                        cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.anc_dscp,
                        2 * 1024 * 1024, err);
        if (!anc_sock_a.is_open()) {
            std::cerr << "Ancillary socket A error: " << err << "\n";
            timeEndPeriod(1);
            return 1;
        }
        if (cfg.st2022_7_enabled) {
            anc_sock_b.open(cfg.local_ip_b, cfg.anc_dest_ip_b, cfg.anc_port_b,
                            cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.anc_dscp,
                            2 * 1024 * 1024, err);
            if (!anc_sock_b.is_open()) {
                std::cerr << "Ancillary socket B (ST 2022-7) error: " << err << "\n";
                timeEndPeriod(1);
                return 1;
            }
        }
    }

    const std::string resolved_src_ip = (cfg.local_ip != "0.0.0.0")
        ? cfg.local_ip
        : (!cfg.audio_only ? video_sock_a.resolved_local_ip() : audio_sock_a.resolved_local_ip());
    const std::string resolved_src_ip_b = cfg.st2022_7_enabled
        ? ((cfg.local_ip_b != "0.0.0.0") ? cfg.local_ip_b : (!cfg.audio_only ? video_sock_b.resolved_local_ip() : audio_sock_b.resolved_local_ip()))
        : "";

    std::string sdp = generate_sdp(cfg, resolved_src_ip, resolved_src_ip_b);
    if (!cfg.sdp_path.empty()) {
        std::ofstream ofs(cfg.sdp_path, std::ios::binary);
        if (ofs) ofs.write(sdp.data(), static_cast<std::streamsize>(sdp.size()));
    }

    if (!cfg.json_status) {
        std::cout << "=== Win2110 Out (Software ST 2110 Sender) ===\n";
        if (cfg.audio_only) {
            std::cout << "Mode:     AUDIO ONLY (ST 2110-30)\n";
        } else {
            std::cout << "Format:   " << cfg.width << "x" << cfg.height
                      << (cfg.psf ? " PsF" : (cfg.interlaced ? " i" : " p"))
                      << " @ " << cfg.exact_framerate_sdp()
                      << " | YCbCr-4:2:2 " << cfg.bit_depth << "-bit"
                      << (cfg.codec == VideoCodecType::IP10 ? " [Blackmagic IP10 10:8]" : "")
                      << " | " << cfg.colorimetry
                      << " | TP=" << cfg.tp_sdp_string() << "\n"
                      << "Video A:  " << cfg.video_dest_ip << ":" << cfg.video_port
                      << " (PT=" << static_cast<int>(cfg.video_pt) << ", est "
                      << std::llround(cfg.estimated_video_mbps()) << " Mbps)\n";
            if (cfg.st2022_7_enabled) {
                std::cout << "Video B:  " << cfg.video_dest_ip_b << ":" << cfg.video_port_b
                          << " (ST 2022-7 DUP)\n";
            }
        }
        if (cfg.audio_enabled) {
            std::cout << "Audio A:  " << cfg.audio_dest_ip << ":" << cfg.audio_port
                      << " (L24/48000/" << cfg.audio_channels << ", ptime=" << cfg.audio_ptime_ms
                      << "ms, PT=" << static_cast<int>(cfg.audio_pt) << ")\n";
            if (cfg.st2022_7_enabled) {
                std::cout << "Audio B:  " << cfg.audio_dest_ip_b << ":" << cfg.audio_port_b
                          << " (ST 2022-7 DUP)\n";
            }
        }
        if (cfg.anc_enabled && !cfg.audio_only) {
            std::cout << "ANC A:    " << cfg.anc_dest_ip << ":" << cfg.anc_port
                      << " (ST 2110-40 smpte291, PT=" << static_cast<int>(cfg.anc_pt) << ")\n";
        }
        std::cout << "PTP v2:   " << (cfg.ptp_enabled ? ("enabled (domain " + std::to_string(cfg.ptp_domain) + ")") : "disabled") << "\n"
                  << "IPMX:     " << (cfg.ipmx_enabled ? "enabled (RTCP SR @ 5 Hz on port+1)" : "disabled") << "\n"
                  << "SDP file: " << cfg.sdp_path << "\nPress Ctrl+C to stop.\n\n";
    } else {
        std::cout << "{\"event\":\"started\",\"srcIp\":\"" << json_escape(resolved_src_ip)
                  << "\",\"srcIpB\":\"" << json_escape(resolved_src_ip_b)
                  << "\",\"sdpPath\":\"" << json_escape(cfg.sdp_path)
                  << "\",\"audioOnly\":" << (cfg.audio_only ? "true" : "false")
                  << ",\"codec\":\"" << (cfg.codec == VideoCodecType::IP10 ? "ip10" : "raw") << "\""
                  << ",\"ipmx\":" << (cfg.ipmx_enabled ? "true" : "false")
                  << ",\"st2022_7\":" << (cfg.st2022_7_enabled ? "true" : "false")
                  << ",\"estVideoMbps\":" << cfg.estimated_video_mbps()
                  << ",\"estAudioMbps\":" << cfg.estimated_audio_mbps() << "}\n" << std::flush;
    }

    VideoStats vstats;
    AudioStats astats;
    AudioControl audio_ctrl;
    audio_ctrl.set_gain_db(cfg.audio_gain_db);
    audio_ctrl.muted.store(cfg.audio_mute, std::memory_order_relaxed);
    if (!cfg.audio_map_csv.empty()) {
        audio_ctrl.set_map_csv(cfg.audio_map_csv, static_cast<int>(cfg.audio_channels));
    }
    AncStats anc_stats;
    std::atomic<uint32_t> live_video_rtp_ts {0};
    std::atomic<uint32_t> live_audio_rtp_ts {0};
    std::atomic<uint64_t> rtcp_pkts_sent {0};

    // Optional stdin control listener for GUI (supports stop/quit + live audio_gain, audio_mute, audio_map!)
    std::thread stop_listener;
    if (!cfg.pipe_use_stdin && cfg.json_status) {
        stop_listener = std::thread([&audio_ctrl, &cfg] {
            std::string line;
            while (std::getline(std::cin, line)) {
                if (line.rfind("audio_gain ", 0) == 0) {
                    try { audio_ctrl.set_gain_db(std::stod(line.substr(11))); } catch (...) {}
                } else if (line.rfind("audio_mute ", 0) == 0) {
                    audio_ctrl.muted.store(line.find('1') != std::string::npos, std::memory_order_relaxed);
                } else if (line.rfind("audio_map ", 0) == 0) {
                    audio_ctrl.set_map_csv(line.substr(10), static_cast<int>(cfg.audio_channels));
                } else if (line.find("stop") != std::string::npos || line.find("quit") != std::string::npos) {
                    g_stop.store(true);
                    break;
                }
            }
        });
        stop_listener.detach();
    }

    // Audio pipeline
    std::unique_ptr<AudioRingBuffer> audio_ring;
    std::unique_ptr<WasapiLoopbackSource> wasapi_src;
    std::unique_ptr<AudioPipeSource> audio_pipe_src;
    std::thread audio_thread;

    if (cfg.audio_enabled) {
        if (cfg.audio_source == AudioSourceType::Loopback) {
            audio_ring = std::make_unique<AudioRingBuffer>(cfg.audio_sample_rate, cfg.audio_channels);
            wasapi_src = std::make_unique<WasapiLoopbackSource>(cfg.audio_sample_rate, cfg.audio_channels, *audio_ring);
            wasapi_src->start();
        } else if (cfg.audio_source == AudioSourceType::Pipe) {
            audio_ring = std::make_unique<AudioRingBuffer>(cfg.audio_sample_rate, cfg.audio_channels);
            audio_pipe_src = std::make_unique<AudioPipeSource>(cfg.audio_pipe_name, cfg.audio_channels, *audio_ring);
            audio_pipe_src->start();
        }

        audio_thread = std::thread([&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            St2110AudioSender asender(cfg, audio_sock_a, cfg.st2022_7_enabled ? &audio_sock_b : nullptr,
                                      astats, audio_ring.get(), ptp.get(), &live_audio_rtp_ts, &audio_ctrl);
            asender.run(g_stop);
        });
    }

    // Video + Ancillary pipeline thread (skipped in --audio-only mode)
    std::thread video_thread;
    if (!cfg.audio_only) {
        video_thread = std::thread([&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

            St2110VideoSender vsender(cfg, video_sock_a, cfg.st2022_7_enabled ? &video_sock_b : nullptr, vstats);
            if (vsender.is_using_rio()) {
                std::cerr << "TX backend: Winsock RIO (registered ring buffer, " << vsender.thread_count() << " thread(s))\n";
            } else {
                std::cerr << "TX backend: Winsock send()" << (vsender.rio_fallback_reason().empty() ? "" : (" (RIO fallback: " + vsender.rio_fallback_reason() + ")")) << "\n";
            }
            std::unique_ptr<St2110AncSender> anc_sender;
            if (cfg.anc_enabled) {
                anc_sender = std::make_unique<St2110AncSender>(
                    cfg, anc_sock_a, cfg.st2022_7_enabled ? &anc_sock_b : nullptr, anc_stats);
            }

            const size_t frame_bytes = static_cast<size_t>(cfg.line_bytes()) * cfg.height;
            // Triple-buffered packed frames so the producer NEVER overwrites the buffer
            // currently being transmitted by the TX thread (eliminates random screen tearing!)
            std::vector<uint8_t> packed_bufs[3] = {
                std::vector<uint8_t>(frame_bytes, 0),
                std::vector<uint8_t>(frame_bytes, 0),
                std::vector<uint8_t>(frame_bytes, 0)
            };
            std::mutex buf_mtx;
            int ready_idx = 0;
            int reading_idx = -1;
            std::atomic<uint64_t> producer_frame_seq {0};
            std::vector<uint8_t> scaled_bgra(static_cast<size_t>(cfg.width) * cfg.height * 4, 0);
            std::vector<uint32_t> xmap;

            std::unique_ptr<PatternSource> pattern_src;
            std::unique_ptr<ScreenSource> screen_src;
            std::unique_ptr<VideoPipeSource> pipe_src;

            if (cfg.video_source == VideoSourceType::Pattern) {
                pattern_src = std::make_unique<PatternSource>(
                    cfg.width, cfg.height, cfg.fps_num, cfg.fps_den, cfg.bit_depth, cfg.pattern_label);
            } else if (cfg.video_source == VideoSourceType::Screen) {
                screen_src = std::make_unique<ScreenSource>();
                std::string serr;
                if (!screen_src->init(cfg.monitor_index, cfg.capture_cursor, serr)) {
                    std::cerr << "Screen capture warning: " << serr << " (falling back to test pattern)\n";
                    screen_src.reset();
                    pattern_src = std::make_unique<PatternSource>(
                        cfg.width, cfg.height, cfg.fps_num, cfg.fps_den, cfg.bit_depth, "NO SCREEN");
                } else {
                    if (!serr.empty()) {
                        std::cerr << "Screen capture info: " << serr << "\n";
                    }
                    std::string gpu_info;
                    bool bt601 = (cfg.colorimetry == "BT601-5");
                    bool is_ip10 = (cfg.codec == VideoCodecType::IP10);
                    if (screen_src->init_gpu_converter(cfg.width, cfg.height, cfg.bit_depth, bt601, gpu_info, is_ip10)) {
                        std::cerr << "GPU converter: " << gpu_info << "\n";
                    } else if (!gpu_info.empty()) {
                        std::cerr << "GPU converter fallback: " << gpu_info << "\n";
                    }
                }
            } else if (cfg.video_source == VideoSourceType::Pipe) {
                pipe_src = std::make_unique<VideoPipeSource>(cfg);
                pipe_src->start();
                pattern_src = std::make_unique<PatternSource>(
                    cfg.width, cfg.height, cfg.fps_num, cfg.fps_den, cfg.bit_depth, "WAITING PIPE");
            }

            // Dedicated producer thread: captures, scales, and color-converts into double-buffered packed_bufs
            // so the ST 2110 TX thread never stalls waiting on DXGI, GDI BitBlt, or pixel conversion!
            std::thread producer_thread([&] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
                uint64_t p_idx = 0;
                uint64_t last_screen_seq = 0;
                const double target_frame_ms = (1000.0 * cfg.fps_den) / cfg.fps_num;
                while (!g_stop.load(std::memory_order_relaxed)) {
                    auto t0 = std::chrono::steady_clock::now();
                    // Pick the unique buffer that is neither currently ready nor currently being sent by TX
                    int write_idx = 0;
                    {
                        std::lock_guard<std::mutex> lk(buf_mtx);
                        for (int i = 0; i < 3; ++i) {
                            if (i != ready_idx && i != reading_idx) { write_idx = i; break; }
                        }
                    }
                    uint8_t* dst = packed_bufs[write_idx].data();
                    bool produced = false;

                    const bool bt601 = (cfg.colorimetry == "BT601-5");
                    const bool is_ip10 = (cfg.codec == VideoCodecType::IP10);
                    auto encode_bgra = [&](const uint8_t* src, int stride) {
                        if (is_ip10) ip10::encode_bgra_to_ip10(src, stride, cfg.width, cfg.height, bt601, dst);
                        else if (cfg.bit_depth == 8) bgra_to_uyvy8(src, stride, cfg.width, cfg.height, dst);
                        else bgra_to_ycbcr422_10(src, stride, cfg.width, cfg.height, dst);
                    };

                    if (cfg.video_source == VideoSourceType::Pipe && pipe_src) {
                        bool has_data = false;
                        const uint8_t* raw = pipe_src->latest_frame(has_data);
                        if (has_data) {
                            if (pipe_src->pixel_format() == PipePixelFormat::UYVY) {
                                if (is_ip10) ip10::encode_uyvy8_to_ip10(raw, cfg.width, cfg.height, dst);
                                else if (cfg.bit_depth == 8) std::memcpy(dst, raw, frame_bytes);
                                else uyvy8_to_ycbcr422_10(raw, cfg.width, cfg.height, dst);
                            } else {
                                encode_bgra(raw, static_cast<int>(cfg.width * 4));
                            }
                            produced = true;
                        } else if (pattern_src) {
                            const uint8_t* bgra = pattern_src->render(p_idx);
                            encode_bgra(bgra, static_cast<int>(cfg.width * 4));
                            produced = true;
                        }
                    } else if (screen_src) {
                        std::string warn;
                        if (screen_src->is_gpu_convert_ready()) {
                            bool updated = false;
                            if (screen_src->grab_packed_gpu(dst, updated, warn)) {
                                if (updated) produced = true;
                            } else {
                                // Fallback to CPU path if GPU compute failed (e.g. device lost)
                                const uint8_t* src_bgra = screen_src->grab_frame(warn);
                                uint64_t cur_seq = screen_src->frame_seq();
                                if (src_bgra && (cur_seq != last_screen_seq || p_idx == 0)) {
                                    last_screen_seq = cur_seq;
                                    const uint32_t sw = screen_src->width();
                                    const uint32_t sh = screen_src->height();
                                    const uint8_t* conv_src = src_bgra;
                                    int conv_stride = static_cast<int>(sw * 4);
                                    if (sw != cfg.width || sh != cfg.height) {
                                        scale_bgra_nn(src_bgra, sw, sh, conv_stride, scaled_bgra.data(), cfg.width, cfg.height, xmap);
                                        conv_src = scaled_bgra.data();
                                        conv_stride = static_cast<int>(cfg.width * 4);
                                    }
                                    encode_bgra(conv_src, conv_stride);
                                    produced = true;
                                }
                            }
                        } else {
                            const uint8_t* src_bgra = screen_src->grab_frame(warn);
                            uint64_t cur_seq = screen_src->frame_seq();
                            if (src_bgra && (cur_seq != last_screen_seq || p_idx == 0)) {
                                last_screen_seq = cur_seq;
                                const uint32_t sw = screen_src->width();
                                const uint32_t sh = screen_src->height();
                                const uint8_t* conv_src = src_bgra;
                                int conv_stride = static_cast<int>(sw * 4);
                                if (sw != cfg.width || sh != cfg.height) {
                                    scale_bgra_nn(src_bgra, sw, sh, conv_stride, scaled_bgra.data(), cfg.width, cfg.height, xmap);
                                    conv_src = scaled_bgra.data();
                                    conv_stride = static_cast<int>(cfg.width * 4);
                                }
                                encode_bgra(conv_src, conv_stride);
                                produced = true;
                            }
                        }
                    } else if (pattern_src) {
                        const uint8_t* bgra = pattern_src->render(p_idx);
                        encode_bgra(bgra, static_cast<int>(cfg.width * 4));
                        produced = true;
                    }

                    if (produced) {
                        {
                            std::lock_guard<std::mutex> lk(buf_mtx);
                            ready_idx = write_idx;
                        }
                        producer_frame_seq.fetch_add(1, std::memory_order_relaxed);
                        ++p_idx;
                    }

                    // Pace producer to target frame rate so it doesn't pin a CPU core at 100% and trigger thermal/PL1 throttling
                    double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    double sleep_ms = target_frame_ms - elapsed_ms;
                    if (sleep_ms > 1.0) {
                        Sleep(static_cast<DWORD>(sleep_ms));
                    } else {
                        Sleep(1); // Always yield >= 1ms so Windows NIC/USB/GPU threads stay responsive
                    }
                }
            });

            // Wait briefly for the very first frame to be ready
            while (producer_frame_seq.load(std::memory_order_relaxed) == 0 && !g_stop.load(std::memory_order_relaxed)) {
                Sleep(1);
            }

            LARGE_INTEGER freq {}, start_qpc {};
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&start_qpc);

            const int64_t frame_period_qpc = static_cast<int64_t>(
                (static_cast<double>(freq.QuadPart) * cfg.fps_den) / cfg.fps_num
            );

            uint64_t frame_index = 0;
            uint32_t rtp_ts_epoch_base = (ptp && ptp->is_locked()) ? ptp->rtp_timestamp(90000) : 0;
            bool was_ptp_locked = ptp && ptp->is_locked();

            while (!g_stop.load(std::memory_order_relaxed)) {
                const int64_t target_frame_start = start_qpc.QuadPart +
                    static_cast<int64_t>((static_cast<double>(frame_index) * freq.QuadPart * cfg.fps_den) / cfg.fps_num);

                // Latch ST 2059-1 epoch offset when PTP transitions to locked
                if (ptp && ptp->is_locked() && !was_ptp_locked) {
                    rtp_ts_epoch_base = ptp->rtp_timestamp(90000) - static_cast<uint32_t>(
                        (frame_index * 90000ULL * cfg.fps_den) / cfg.fps_num);
                    was_ptp_locked = true;
                }

                // Atomically pin the latest ready buffer for the entire duration of send_frame() (100% tear-free!)
                int cur_buf_idx = 0;
                {
                    std::lock_guard<std::mutex> lk(buf_mtx);
                    cur_buf_idx = ready_idx;
                    reading_idx = cur_buf_idx;
                }
                const uint8_t* frame_to_send = packed_bufs[cur_buf_idx].data();

                LARGE_INTEGER now {};
                QueryPerformanceCounter(&now);
                int64_t send_start = target_frame_start;
                const int64_t vblank_offset_qpc = cfg.vblank_gap
                    ? static_cast<int64_t>(static_cast<double>(frame_period_qpc) * std::clamp(cfg.active_window_ratio, 0.50, 0.99))
                    : frame_period_qpc;
                int64_t send_end = target_frame_start + vblank_offset_qpc;

                if (now.QuadPart > target_frame_start + frame_period_qpc) {
                    vstats.late_frames.fetch_add(1, std::memory_order_relaxed);
                    send_start = now.QuadPart;
                    send_end = send_start + vblank_offset_qpc;
                    if (now.QuadPart - target_frame_start > frame_period_qpc * 5) {
                        start_qpc = now;
                        frame_index = 0;
                        send_start = now.QuadPart;
                        send_end = send_start + vblank_offset_qpc;
                    }
                } else if (now.QuadPart > target_frame_start) {
                    send_start = now.QuadPart;
                    send_end = std::max(send_start, target_frame_start + vblank_offset_qpc);
                }

                const uint32_t rtp_ts = rtp_ts_epoch_base + static_cast<uint32_t>(
                    (frame_index * 90000ULL * cfg.fps_den) / cfg.fps_num
                );
                live_video_rtp_ts.store(rtp_ts, std::memory_order_relaxed);

                // Send ST 2110-40 ancillary packet right at frame start (and field 2 if interlaced)
                if (anc_sender) {
                    anc_sender->send_frame_anc(frame_index, rtp_ts, 0);
                }

                vsender.send_frame(frame_to_send, rtp_ts, send_start, send_end, g_stop);
                {
                    std::lock_guard<std::mutex> lk(buf_mtx);
                    reading_idx = -1;
                }

                if (anc_sender && cfg.interlaced) {
                    uint32_t field_delta = static_cast<uint32_t>((90000ULL * cfg.fps_den) / (cfg.fps_num * 2ULL));
                    anc_sender->send_frame_anc(frame_index, rtp_ts + field_delta, 1);
                }
                ++frame_index;
            }

            if (producer_thread.joinable()) producer_thread.join();
            if (pipe_src) pipe_src->stop();
        });
    }

    // IPMX / VSF TR-10 RTCP Sender Reports thread (sends SR+SDES CNAME on RTP port + 1 at ~5 Hz)
    std::thread rtcp_thread;
    if (cfg.ipmx_enabled) {
        rtcp_thread = std::thread([&] {
            char host_buf[128] = "win2110";
            DWORD host_len = sizeof(host_buf);
            GetComputerNameA(host_buf, &host_len);
            std::string cname = std::string("win2110@") + host_buf;

            RtcpSender v_rtcp, a_rtcp, anc_rtcp;
            std::string rerr;
            if (!cfg.audio_only) {
                v_rtcp.open(cfg.local_ip, cfg.video_dest_ip, static_cast<uint16_t>(cfg.video_port + 1),
                            cfg.local_ip_b, cfg.video_dest_ip_b, static_cast<uint16_t>(cfg.video_port_b + 1),
                            cfg.st2022_7_enabled, cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.video_dscp,
                            cfg.video_ssrc, 90000, cname, rerr);
            }
            if (cfg.audio_enabled) {
                a_rtcp.open(cfg.local_ip, cfg.audio_dest_ip, static_cast<uint16_t>(cfg.audio_port + 1),
                            cfg.local_ip_b, cfg.audio_dest_ip_b, static_cast<uint16_t>(cfg.audio_port_b + 1),
                            cfg.st2022_7_enabled, cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.audio_dscp,
                            cfg.audio_ssrc, cfg.audio_sample_rate, cname, rerr);
            }
            if (cfg.anc_enabled && !cfg.audio_only) {
                anc_rtcp.open(cfg.local_ip, cfg.anc_dest_ip, static_cast<uint16_t>(cfg.anc_port + 1),
                              cfg.local_ip_b, cfg.anc_dest_ip_b, static_cast<uint16_t>(cfg.anc_port_b + 1),
                              cfg.st2022_7_enabled, cfg.ttl, cfg.multicast_loop, cfg.enable_dscp, cfg.anc_dscp,
                              cfg.anc_ssrc, 90000, cname, rerr);
            }

            const DWORD interval = std::max<DWORD>(50, cfg.rtcp_interval_ms);
            while (!g_stop.load(std::memory_order_relaxed)) {
                uint64_t sent = 0;
                uint32_t vts = live_video_rtp_ts.load(std::memory_order_relaxed);
                uint32_t ats = live_audio_rtp_ts.load(std::memory_order_relaxed);
                if (v_rtcp.is_open()) {
                    v_rtcp.send_sr(vts,
                                   static_cast<uint32_t>(vstats.packets_sent.load(std::memory_order_relaxed)),
                                   static_cast<uint32_t>(vstats.bytes_sent.load(std::memory_order_relaxed)),
                                   &sent);
                }
                if (a_rtcp.is_open()) {
                    a_rtcp.send_sr(ats,
                                   static_cast<uint32_t>(astats.packets_sent.load(std::memory_order_relaxed)),
                                   static_cast<uint32_t>(astats.bytes_sent.load(std::memory_order_relaxed)),
                                   &sent);
                }
                if (anc_rtcp.is_open()) {
                    anc_rtcp.send_sr(vts,
                                     static_cast<uint32_t>(anc_stats.packets_sent.load(std::memory_order_relaxed)),
                                     static_cast<uint32_t>(anc_stats.bytes_sent.load(std::memory_order_relaxed)),
                                     &sent);
                }
                if (sent > 0) rtcp_pkts_sent.fetch_add(sent, std::memory_order_relaxed);
                Sleep(interval);
            }
        });
    }

    // Telemetry loop
    auto t_start = std::chrono::steady_clock::now();
    auto t_prev = t_start;
    uint64_t prev_frames = 0, prev_vbytes = 0, prev_abytes = 0, prev_vpkts = 0;
    bool sdp_rewritten_for_ptp = false;

    while (!g_stop.load(std::memory_order_relaxed)) {
        Sleep(cfg.status_interval_ms);
        auto t_now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(t_now - t_prev).count();
        double uptime = std::chrono::duration<double>(t_now - t_start).count();
        if (dt <= 0.0) continue;

        PtpStatus ps;
        if (ptp) {
            ps = ptp->status();
            if (ps.locked && !sdp_rewritten_for_ptp && !cfg.sdp_path.empty()) {
                std::string updated_sdp = generate_sdp(cfg, resolved_src_ip, resolved_src_ip_b, ps.gm_id, true);
                std::ofstream ofs(cfg.sdp_path, std::ios::binary);
                if (ofs) ofs.write(updated_sdp.data(), static_cast<std::streamsize>(updated_sdp.size()));
                sdp_rewritten_for_ptp = true;
            }
        }

        uint64_t cur_frames = vstats.frames_sent.load();
        uint64_t cur_vbytes = vstats.bytes_sent.load();
        uint64_t cur_vpkts  = vstats.packets_sent.load();
        uint64_t cur_late   = vstats.late_frames.load();
        uint64_t cur_verr   = vstats.send_errors.load() + astats.send_errors.load() + anc_stats.send_errors.load();
        uint64_t cur_jitter = vstats.max_jitter_us.exchange(0);
        uint64_t cur_abytes = astats.bytes_sent.load();
        uint64_t cur_apkts  = astats.packets_sent.load();
        uint64_t cur_anc    = anc_stats.packets_sent.load();
        uint64_t cur_rtcp   = rtcp_pkts_sent.load();
        auto to_db = [](float lin) -> double {
            return (lin <= 0.0001f) ? -80.0 : std::max(-80.0, 20.0 * std::log10(static_cast<double>(lin)));
        };
        double peak_db_l = to_db(astats.peak_lin_l.exchange(0.0f));
        double peak_db_r = to_db(astats.peak_lin_r.exchange(0.0f));
        double peak_db_m = to_db(astats.peak_lin_max.exchange(0.0f));

        double fps_actual = static_cast<double>(cur_frames - prev_frames) / dt;
        double v_mbps = (static_cast<double>(cur_vbytes - prev_vbytes) * 8.0) / (dt * 1e6);
        double a_mbps = (static_cast<double>(cur_abytes - prev_abytes) * 8.0) / (dt * 1e6);
        double pps = static_cast<double>(cur_vpkts - prev_vpkts) / dt;

        prev_frames = cur_frames;
        prev_vbytes = cur_vbytes;
        prev_vpkts  = cur_vpkts;
        prev_abytes = cur_abytes;
        t_prev = t_now;

        if (cfg.json_status) {
            std::printf("{\"event\":\"stats\",\"uptime\":%.1f,\"fps\":%.2f,\"videoMbps\":%.2f,"
                        "\"audioMbps\":%.2f,\"pps\":%.0f,\"frames\":%llu,\"audioPkts\":%llu,\"ancPkts\":%llu,\"rtcpPkts\":%llu,"
                        "\"lateFrames\":%llu,\"errors\":%llu,\"maxJitterUs\":%llu,"
                        "\"audioPeakDb\":[%.1f,%.1f,%.1f],"
                        "\"ptpLocked\":%s,\"ptpDomain\":%u,\"ptpGmId\":\"%s\",\"ptpOffsetUs\":%lld,\"ipmx\":%s}\n",
                        uptime, fps_actual, v_mbps, a_mbps, pps,
                        static_cast<unsigned long long>(cur_frames),
                        static_cast<unsigned long long>(cur_apkts),
                        static_cast<unsigned long long>(cur_anc),
                        static_cast<unsigned long long>(cur_rtcp),
                        static_cast<unsigned long long>(cur_late),
                        static_cast<unsigned long long>(cur_verr),
                        static_cast<unsigned long long>(cur_jitter),
                        peak_db_l, peak_db_r, peak_db_m,
                        ps.locked ? "true" : "false",
                        static_cast<unsigned>(ps.domain),
                        json_escape(ps.gm_id).c_str(),
                        static_cast<long long>(ps.offset_us),
                        cfg.ipmx_enabled ? "true" : "false");
            std::fflush(stdout);
        } else {
            std::printf("\r[TX %5.1fs] %.2f fps | V: %.1f Mbps | A: %.2f Mbps | ANC: %llu | PTP: %s | err: %llu   ",
                        uptime, fps_actual, v_mbps, a_mbps,
                        static_cast<unsigned long long>(cur_anc),
                        ps.locked ? "LOCK" : "FREE",
                        static_cast<unsigned long long>(cur_verr));
            std::fflush(stdout);
        }

        if (cfg.duration_seconds > 0 && uptime >= static_cast<double>(cfg.duration_seconds)) {
            g_stop.store(true);
            break;
        }
    }

    if (video_thread.joinable()) video_thread.join();
    if (audio_thread.joinable()) audio_thread.join();
    if (rtcp_thread.joinable()) rtcp_thread.join();
    if (wasapi_src) wasapi_src->stop();
    if (audio_pipe_src) audio_pipe_src->stop();
    if (ptp) ptp->stop();

    timeEndPeriod(1);

    if (!cfg.json_status) {
        std::cout << "\nStopped cleanly. Frames: " << vstats.frames_sent.load()
                  << ", Audio pkts: " << astats.packets_sent.load()
                  << ", ANC pkts: " << anc_stats.packets_sent.load()
                  << ", RTCP pkts: " << rtcp_pkts_sent.load() << "\n";
    } else {
        std::cout << "{\"event\":\"stopped\",\"frames\":" << vstats.frames_sent.load()
                  << ",\"audioPkts\":" << astats.packets_sent.load()
                  << ",\"ancPkts\":" << anc_stats.packets_sent.load()
                  << ",\"rtcpPkts\":" << rtcp_pkts_sent.load() << "}\n" << std::flush;
    }
    return 0;
}
