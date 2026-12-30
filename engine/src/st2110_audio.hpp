#pragma once

#include <cstdint>
#include <vector>
#include <atomic>
#include <cmath>
#include <algorithm>
#include <intrin.h>

#include <windows.h>

#include "config.hpp"
#include "rtp_socket.hpp"
#include "st2110_ptp.hpp"

namespace win2110 {

struct AudioControl {
    std::atomic<float> gain_linear {1.0f};
    std::atomic<bool> muted {false};
    // Lock-free channel routing map: output channel c reads input channel map[c] (-1 = silence)
    std::atomic<int> map[64];

    AudioControl() {
        for (int i = 0; i < 64; ++i) map[i].store(i, std::memory_order_relaxed);
    }

    void set_gain_db(double db) {
        if (db <= -59.5) gain_linear.store(0.0f, std::memory_order_relaxed);
        else gain_linear.store(static_cast<float>(std::pow(10.0, std::clamp(db, -60.0, 12.0) / 20.0)), std::memory_order_relaxed);
    }

    void set_map_csv(const std::string& csv, int num_ch) {
        // Accepts 0-based indices (e.g. "0,1,0,1" or "-1,0") matching IS-08; defaults remaining to identity
        int idx = 0;
        size_t pos = 0;
        while (pos < csv.size() && idx < 64) {
            size_t comma = csv.find(',', pos);
            std::string tok = (comma == std::string::npos) ? csv.substr(pos) : csv.substr(pos, comma - pos);
            try {
                int v = std::stoi(tok);
                if (v < -1 || v >= num_ch) v = -1;
                map[idx].store(v, std::memory_order_relaxed);
            } catch (...) {
                map[idx].store(idx < num_ch ? idx : -1, std::memory_order_relaxed);
            }
            ++idx;
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        for (; idx < 64; ++idx) {
            map[idx].store(idx < num_ch ? idx : -1, std::memory_order_relaxed);
        }
    }
};

struct AudioStats {
    std::atomic<uint64_t> packets_sent {0};
    std::atomic<uint64_t> bytes_sent {0};
    std::atomic<uint64_t> send_errors {0};
    std::atomic<float> peak_lin_max {0.0f};
    std::atomic<float> peak_lin_l {0.0f};
    std::atomic<float> peak_lin_r {0.0f};
};

// SPSC float ring buffer for interleaved PCM audio samples (supports up to 64ch Level C)
class AudioRingBuffer {
public:
    explicit AudioRingBuffer(size_t capacity_frames, uint32_t channels)
        : cap_(capacity_frames), ch_(channels), data_(capacity_frames * channels, 0.0f) {}

    void push_frames(const float* samples, size_t frame_count) {
        size_t w = write_.load(std::memory_order_relaxed);
        size_t r = read_.load(std::memory_order_acquire);
        size_t used = w - r;
        size_t avail = (cap_ > used) ? (cap_ - used) : 0;
        size_t n = std::min(frame_count, avail);
        for (size_t i = 0; i < n; ++i) {
            size_t idx = ((w + i) % cap_) * ch_;
            for (uint32_t c = 0; c < ch_; ++c) {
                data_[idx + c] = samples[i * ch_ + c];
            }
        }
        write_.store(w + n, std::memory_order_release);
    }

    size_t pop_frames(float* out, size_t frame_count) {
        size_t r = read_.load(std::memory_order_relaxed);
        size_t w = write_.load(std::memory_order_acquire);
        size_t avail = w - r;
        size_t n = std::min(frame_count, avail);
        for (size_t i = 0; i < n; ++i) {
            size_t idx = ((r + i) % cap_) * ch_;
            for (uint32_t c = 0; c < ch_; ++c) {
                out[i * ch_ + c] = data_[idx + c];
            }
        }
        for (size_t i = n; i < frame_count; ++i) {
            for (uint32_t c = 0; c < ch_; ++c) {
                out[i * ch_ + c] = 0.0f;
            }
        }
        read_.store(r + n, std::memory_order_release);
        return n;
    }

    uint32_t channels() const { return ch_; }

private:
    size_t cap_;
    uint32_t ch_;
    std::vector<float> data_;
    std::atomic<size_t> write_ {0};
    std::atomic<size_t> read_ {0};
};

// SMPTE ST 2110-30 / AES67 L24 48 kHz Audio Sender (Levels A, B, and C up to 64 ch @ 0.125 ms)
// Supports ST 2022-7 dual-leg redundant output & ST 2059-1 PTP epoch-aligned timestamps.
class St2110AudioSender {
public:
    St2110AudioSender(const Config& cfg,
                      RtpSocket& sock_a,
                      RtpSocket* sock_b,
                      AudioStats& stats,
                      AudioRingBuffer* ext_ring = nullptr,
                      PtpFollower* ptp = nullptr,
                      std::atomic<uint32_t>* live_rtp_ts = nullptr,
                      AudioControl* ctrl = nullptr)
        : cfg_(cfg), sock_a_(sock_a), sock_b_(sock_b), stats_(stats), ext_ring_(ext_ring), ptp_(ptp), live_rtp_ts_(live_rtp_ts), ctrl_(ctrl) {
        spp_ = cfg_.audio_samples_per_packet();
        payload_bytes_ = spp_ * cfg_.audio_channels * 3u;
        pkt_buf_.resize(12 + payload_bytes_);
        pcm_tmp_.resize(static_cast<size_t>(spp_) * cfg_.audio_channels, 0.0f);
        pcm_out_.resize(static_cast<size_t>(spp_) * cfg_.audio_channels, 0.0f);
        QueryPerformanceFrequency(&qpc_freq_);
    }

    void run(const std::atomic<bool>& stop_flag) {
        constexpr double kTwoPi = 6.28318530717958647692;
        uint8_t* pkt = pkt_buf_.data();
        pkt[0] = 0x80;
        pkt[1] = static_cast<uint8_t>(cfg_.audio_pt & 0x7F);
        pkt[8]  = static_cast<uint8_t>((cfg_.audio_ssrc >> 24) & 0xFF);
        pkt[9]  = static_cast<uint8_t>((cfg_.audio_ssrc >> 16) & 0xFF);
        pkt[10] = static_cast<uint8_t>((cfg_.audio_ssrc >> 8) & 0xFF);
        pkt[11] = static_cast<uint8_t>(cfg_.audio_ssrc & 0xFF);

        uint16_t seq = 0;
        uint32_t rtp_ts = (ptp_ && ptp_->is_locked()) ? ptp_->rtp_timestamp(cfg_.audio_sample_rate) : 0;
        uint64_t pkt_index = 0;
        uint64_t sample_index = 0;

        const double pkt_interval_s = static_cast<double>(spp_) / static_cast<double>(cfg_.audio_sample_rate);
        const double ticks_per_pkt = pkt_interval_s * static_cast<double>(qpc_freq_.QuadPart);
        const double ticks_per_us = static_cast<double>(qpc_freq_.QuadPart) / 1e6;

        LARGE_INTEGER start {};
        QueryPerformanceCounter(&start);

        // Windows 10/11 high-resolution waitable timer (avoids burning 100% of a CPU core at 0.125ms ptime!)
        HANDLE hi_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

        while (!stop_flag.load(std::memory_order_relaxed)) {
            if (cfg_.audio_source == AudioSourceType::Tone) {
                for (uint32_t s = 0; s < spp_; ++s) {
                    double t = static_cast<double>(sample_index + s) / static_cast<double>(cfg_.audio_sample_rate);
                    float ch0 = static_cast<float>(0.1258 * std::sin(kTwoPi * 1000.0 * t));
                    float ch1 = static_cast<float>(0.1258 * std::sin(kTwoPi * 400.0 * t));
                    if ((sample_index + s) % cfg_.audio_sample_rate < 480) {
                        ch0 = static_cast<float>(0.25 * std::sin(kTwoPi * 2000.0 * t));
                        ch1 = ch0;
                    }
                    for (uint32_t c = 0; c < cfg_.audio_channels; ++c) {
                        pcm_tmp_[static_cast<size_t>(s) * cfg_.audio_channels + c] =
                            (c == 0) ? ch0 : ((c == 1) ? ch1 : ch0 * 0.5f);
                    }
                }
            } else if ((cfg_.audio_source == AudioSourceType::Loopback || cfg_.audio_source == AudioSourceType::Pipe) && ext_ring_) {
                ext_ring_->pop_frames(pcm_tmp_.data(), spp_);
            } else {
                std::fill(pcm_tmp_.begin(), pcm_tmp_.end(), 0.0f);
            }

            pkt[2] = static_cast<uint8_t>((seq >> 8) & 0xFF);
            pkt[3] = static_cast<uint8_t>(seq & 0xFF);
            pkt[4] = static_cast<uint8_t>((rtp_ts >> 24) & 0xFF);
            pkt[5] = static_cast<uint8_t>((rtp_ts >> 16) & 0xFF);
            pkt[6] = static_cast<uint8_t>((rtp_ts >> 8) & 0xFF);
            pkt[7] = static_cast<uint8_t>(rtp_ts & 0xFF);

            // Apply live channel mapping (IS-08), master gain, and mute + track peak levels
            const float gain = (ctrl_ && !ctrl_->muted.load(std::memory_order_relaxed))
                ? ctrl_->gain_linear.load(std::memory_order_relaxed)
                : (ctrl_ ? 0.0f : 1.0f);
            const uint32_t nch = cfg_.audio_channels;
            float pk_max = 0.0f, pk_l = 0.0f, pk_r = 0.0f;

            uint8_t* dst = pkt + 12;
            for (uint32_t s = 0; s < spp_; ++s) {
                const float* in_frame = pcm_tmp_.data() + static_cast<size_t>(s) * nch;
                for (uint32_t c = 0; c < nch; ++c) {
                    int src_ch = ctrl_ ? ctrl_->map[c].load(std::memory_order_relaxed) : static_cast<int>(c);
                    float v = (src_ch >= 0 && static_cast<uint32_t>(src_ch) < nch) ? (in_frame[src_ch] * gain) : 0.0f;
                    v = std::clamp(v, -1.0f, 1.0f);
                    float av = std::fabs(v);
                    if (av > pk_max) pk_max = av;
                    if (c == 0 && av > pk_l) pk_l = av;
                    if (c == 1 && av > pk_r) pk_r = av;
                    int32_t s24 = static_cast<int32_t>(std::llround(static_cast<double>(v) * 8388607.0));
                    dst[0] = static_cast<uint8_t>((s24 >> 16) & 0xFF);
                    dst[1] = static_cast<uint8_t>((s24 >> 8) & 0xFF);
                    dst[2] = static_cast<uint8_t>(s24 & 0xFF);
                    dst += 3;
                }
            }
            // Publish max peak seen since last telemetry read (CAS loop)
            auto bump = [](std::atomic<float>& target, float val) {
                float prev = target.load(std::memory_order_relaxed);
                while (val > prev && !target.compare_exchange_weak(prev, val, std::memory_order_relaxed)) {}
            };
            bump(stats_.peak_lin_max, pk_max);
            bump(stats_.peak_lin_l, pk_l);
            bump(stats_.peak_lin_r, pk_r);

            const int64_t target_qpc = start.QuadPart + static_cast<int64_t>(pkt_index * ticks_per_pkt);
            LARGE_INTEGER now {};
            QueryPerformanceCounter(&now);
            if (now.QuadPart < target_qpc && !stop_flag.load(std::memory_order_relaxed)) {
                double rem_us = static_cast<double>(target_qpc - now.QuadPart) / ticks_per_us;
                if (hi_timer && rem_us > 100.0) {
                    LARGE_INTEGER due {};
                    // Relative wait in 100ns units (negative = relative), wake ~50us early to polish
                    int64_t wait_100ns = -static_cast<int64_t>((rem_us - 40.0) * 10.0);
                    if (wait_100ns < -100) {
                        due.QuadPart = wait_100ns;
                        SetWaitableTimer(hi_timer, &due, 0, nullptr, nullptr, FALSE);
                        WaitForSingleObject(hi_timer, 10);
                    }
                    QueryPerformanceCounter(&now);
                }
                while (now.QuadPart < target_qpc && !stop_flag.load(std::memory_order_relaxed)) {
                    double r = static_cast<double>(target_qpc - now.QuadPart) / ticks_per_us;
                    if (r > 1500.0) Sleep(1);
                    else _mm_pause();
                    QueryPerformanceCounter(&now);
                }
            }

            if (stop_flag.load(std::memory_order_relaxed)) break;

            const int pkt_len = static_cast<int>(12 + payload_bytes_);
            bool ok_a = sock_a_.send_packet(pkt, pkt_len);
            bool ok_b = (!sock_b_ || !sock_b_->is_open()) ? true : sock_b_->send_packet(pkt, pkt_len);

            if (ok_a) {
                stats_.packets_sent.fetch_add(1, std::memory_order_relaxed);
                stats_.bytes_sent.fetch_add(static_cast<uint64_t>(pkt_len), std::memory_order_relaxed);
            } else {
                stats_.send_errors.fetch_add(1, std::memory_order_relaxed);
            }
            if (!ok_b) {
                stats_.send_errors.fetch_add(1, std::memory_order_relaxed);
            }

            ++seq;
            rtp_ts += spp_;
            if (live_rtp_ts_) live_rtp_ts_->store(rtp_ts, std::memory_order_relaxed);
            sample_index += spp_;
            ++pkt_index;

            if (now.QuadPart - target_qpc > qpc_freq_.QuadPart / 4) {
                start = now;
                pkt_index = 0;
            }
        }

        if (hi_timer) CloseHandle(hi_timer);
    }

private:
    const Config& cfg_;
    RtpSocket& sock_a_;
    RtpSocket* sock_b_;
    AudioStats& stats_;
    AudioRingBuffer* ext_ring_;
    PtpFollower* ptp_;
    std::atomic<uint32_t>* live_rtp_ts_ = nullptr;
    AudioControl* ctrl_ = nullptr;

    uint32_t spp_ = 48;
    uint32_t payload_bytes_ = 288;
    std::vector<uint8_t> pkt_buf_;
    std::vector<float> pcm_tmp_;
    std::vector<float> pcm_out_;
    LARGE_INTEGER qpc_freq_ {};
};

} // namespace win2110
