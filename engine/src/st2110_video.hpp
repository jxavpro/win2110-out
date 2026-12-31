#pragma once

#include <cstdint>
#include <vector>
#include <atomic>
#include <thread>
#include <memory>
#include <cstring>
#include <algorithm>
#include <intrin.h>

#include <windows.h>

#include "config.hpp"
#include "rtp_socket.hpp"
#include "rio_socket.hpp"

namespace win2110 {

struct VideoStats {
    std::atomic<uint64_t> frames_sent {0};
    std::atomic<uint64_t> packets_sent {0};
    std::atomic<uint64_t> bytes_sent {0};
    std::atomic<uint64_t> late_frames {0};
    std::atomic<uint64_t> send_errors {0};
    std::atomic<uint64_t> max_jitter_us {0};
};

class St2110VideoSender {
public:
    St2110VideoSender(const Config& cfg, RtpSocket& sock_a, RtpSocket* sock_b, VideoStats& stats)
        : cfg_(cfg), sock_a_(sock_a), sock_b_(sock_b), stats_(stats) {
        pg_bytes_ = (cfg_.codec == VideoCodecType::IP10) ? 4u : ((cfg_.bit_depth == 10) ? 5u : 4u);
        line_bytes_ = cfg_.line_bytes();
        pkt_payload_ = cfg_.optimal_packet_payload();
        pg_per_line_ = cfg_.width / 2;
        pg_per_pkt_ = pkt_payload_ / pg_bytes_;
        pkts_per_line_ = (pg_per_line_ + pg_per_pkt_ - 1) / pg_per_pkt_;
        total_pkts_per_frame_ = pkts_per_line_ * cfg_.height;

        num_threads_ = std::clamp<uint32_t>(cfg_.tx_threads, 1u, 8u);
        if (num_threads_ > cfg_.height) num_threads_ = 1u;

        // Per-worker packet buffers
        worker_bufs_.resize(num_threads_);
        for (auto& b : worker_bufs_) {
            b.resize(20 + pkt_payload_);
        }

        QueryPerformanceFrequency(&qpc_freq_);

        // Try Winsock Registered I/O (RIO) batched ring-buffer sockets first (zero-copy RAM -> NIC)
        if (cfg_.use_rio) {
            rio_socks_a_.resize(num_threads_);
            const bool want_b = (sock_b_ && sock_b_->is_open());
            if (want_b) rio_socks_b_.resize(num_threads_);
            bool all_ok = true;
            for (uint32_t i = 0; i < num_threads_; ++i) {
                std::string rerr;
                rio_socks_a_[i] = std::make_unique<RioUdpSocket>();
                if (!rio_socks_a_[i]->open(cfg_.local_ip, cfg_.video_dest_ip, cfg_.video_port,
                                           cfg_.ttl, cfg_.multicast_loop, cfg_.enable_dscp, cfg_.video_dscp,
                                           cfg_.sndbuf_bytes, rerr)) {
                    rio_err_ = rerr;
                    all_ok = false;
                    break;
                }
                if (want_b) {
                    rio_socks_b_[i] = std::make_unique<RioUdpSocket>();
                    if (!rio_socks_b_[i]->open(cfg_.local_ip_b, cfg_.video_dest_ip_b, cfg_.video_port_b,
                                               cfg_.ttl, cfg_.multicast_loop, cfg_.enable_dscp, cfg_.video_dscp,
                                               cfg_.sndbuf_bytes, rerr)) {
                        rio_err_ = rerr;
                        all_ok = false;
                        break;
                    }
                }
            }
            if (all_ok) {
                using_rio_ = true;
            } else {
                rio_socks_a_.clear();
                rio_socks_b_.clear();
                using_rio_ = false;
            }
        }

        // Open extra sockets & persistent worker pool when tx_threads > 1
        if (num_threads_ > 1) {
            if (!using_rio_) {
                extra_socks_a_.resize(num_threads_ - 1);
                if (sock_b_ && sock_b_->is_open()) {
                    extra_socks_b_.resize(num_threads_ - 1);
                }
                for (uint32_t i = 0; i < num_threads_ - 1; ++i) {
                    std::string err;
                    extra_socks_a_[i] = std::make_unique<RtpSocket>();
                    extra_socks_a_[i]->open(cfg_.local_ip, cfg_.video_dest_ip, cfg_.video_port,
                                            cfg_.ttl, cfg_.multicast_loop, cfg_.enable_dscp, cfg_.video_dscp,
                                            cfg_.sndbuf_bytes, err);
                    if (!extra_socks_a_[i]->is_open()) {
                        extra_socks_a_.clear();
                        extra_socks_b_.clear();
                        num_threads_ = 1;
                        break;
                    }
                    if (sock_b_ && sock_b_->is_open()) {
                        extra_socks_b_[i] = std::make_unique<RtpSocket>();
                        extra_socks_b_[i]->open(cfg_.local_ip_b, cfg_.video_dest_ip_b, cfg_.video_port_b,
                                                cfg_.ttl, cfg_.multicast_loop, cfg_.enable_dscp, cfg_.video_dscp,
                                                cfg_.sndbuf_bytes, err);
                    }
                }
            }

            if (num_threads_ > 1) {
                workers_.reserve(num_threads_ - 1);
                for (uint32_t tid = 1; tid < num_threads_; ++tid) {
                    workers_.emplace_back([this, tid] {
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                        worker_loop(tid);
                    });
                }
            }
        }
    }

    ~St2110VideoSender() {
        shutdown_workers();
    }

    void shutdown_workers() {
        if (!workers_.empty()) {
            workers_stop_.store(true, std::memory_order_release);
            // Bump generation so sleeping workers wake and exit
            pass_gen_.fetch_add(1, std::memory_order_release);
            for (auto& w : workers_) {
                if (w.joinable()) w.join();
            }
            workers_.clear();
        }
    }

    uint32_t packets_per_frame() const { return total_pkts_per_frame_; }
    uint32_t packet_payload_bytes() const { return pkt_payload_; }
    uint32_t thread_count() const { return num_threads_; }
    bool is_using_rio() const { return using_rio_; }
    const std::string& rio_fallback_reason() const { return rio_err_; }

    void send_frame(const uint8_t* frame_data,
                    uint32_t rtp_ts_base,
                    int64_t frame_start_qpc,
                    int64_t frame_end_qpc,
                    const std::atomic<bool>& stop_flag) {
        if (cfg_.interlaced) {
            int64_t mid_qpc = frame_start_qpc + (frame_end_qpc - frame_start_qpc) / 2;
            uint32_t field_ts_delta = static_cast<uint32_t>(
                (90000ULL * cfg_.fps_den) / (cfg_.fps_num * 2ULL)
            );
            dispatch_pass(frame_data, rtp_ts_base, 0, frame_start_qpc, mid_qpc, stop_flag);
            dispatch_pass(frame_data, rtp_ts_base + field_ts_delta, 1, mid_qpc, frame_end_qpc, stop_flag);
        } else {
            dispatch_pass(frame_data, rtp_ts_base, -1, frame_start_qpc, frame_end_qpc, stop_flag);
        }
        stats_.frames_sent.fetch_add(1, std::memory_order_relaxed);
    }

private:
    struct PassJob {
        const uint8_t* frame_data = nullptr;
        uint32_t rtp_ts = 0;
        int field_mode = -1;
        int64_t pass_start_qpc = 0;
        int64_t pass_end_qpc = 0;
        uint32_t pass_base_seq = 0;
        uint32_t rows_in_pass = 0;
        const std::atomic<bool>* stop_flag = nullptr;
    };

    void dispatch_pass(const uint8_t* frame_data,
                       uint32_t rtp_ts,
                       int field_mode,
                       int64_t pass_start_qpc,
                       int64_t pass_end_qpc,
                       const std::atomic<bool>& stop_flag) {
        const uint32_t rows_in_pass = (field_mode >= 0)
            ? ((cfg_.height + (field_mode == 0 ? 1u : 0u)) / 2u)
            : cfg_.height;
        const uint32_t total_pkts = pkts_per_line_ * rows_in_pass;
        const uint32_t base_seq = seq_;

        if (num_threads_ == 1) {
            send_slice(0, frame_data, rtp_ts, field_mode, pass_start_qpc, pass_end_qpc,
                       base_seq, rows_in_pass, 0, rows_in_pass, stop_flag);
            seq_ = base_seq + total_pkts;
            return;
        }

        // Publish job for all worker threads
        job_.frame_data = frame_data;
        job_.rtp_ts = rtp_ts;
        job_.field_mode = field_mode;
        job_.pass_start_qpc = pass_start_qpc;
        job_.pass_end_qpc = pass_end_qpc;
        job_.pass_base_seq = base_seq;
        job_.rows_in_pass = rows_in_pass;
        job_.stop_flag = &stop_flag;

        done_count_.store(0, std::memory_order_release);
        pass_gen_.fetch_add(1, std::memory_order_release);

        // Calling thread executes slice 0
        uint32_t slice_rows = (rows_in_pass + num_threads_ - 1) / num_threads_;
        uint32_t r_end = std::min(rows_in_pass, slice_rows);
        send_slice(0, frame_data, rtp_ts, field_mode, pass_start_qpc, pass_end_qpc,
                   base_seq, rows_in_pass, 0, r_end, stop_flag);

        // Wait for worker threads 1..N-1 to finish their slices
        const uint32_t expected = num_threads_ - 1;
        while (done_count_.load(std::memory_order_acquire) < expected) {
            if (stop_flag.load(std::memory_order_relaxed)) break;
            _mm_pause();
        }

        seq_ = base_seq + total_pkts;
    }

    void worker_loop(uint32_t tid) {
        uint64_t seen_gen = 0;
        while (!workers_stop_.load(std::memory_order_acquire)) {
            uint64_t g = pass_gen_.load(std::memory_order_acquire);
            if (g == seen_gen) {
                _mm_pause();
                continue;
            }
            seen_gen = g;
            if (workers_stop_.load(std::memory_order_acquire)) break;

            const PassJob& j = job_;
            uint32_t slice_rows = (j.rows_in_pass + num_threads_ - 1) / num_threads_;
            uint32_t r_start = tid * slice_rows;
            uint32_t r_end = std::min(j.rows_in_pass, r_start + slice_rows);
            if (r_start < r_end && j.frame_data && j.stop_flag) {
                send_slice(tid, j.frame_data, j.rtp_ts, j.field_mode,
                           j.pass_start_qpc, j.pass_end_qpc,
                           j.pass_base_seq, j.rows_in_pass,
                           r_start, r_end, *j.stop_flag);
            }
            done_count_.fetch_add(1, std::memory_order_release);
        }
    }

    void send_slice(uint32_t tid,
                    const uint8_t* frame_data,
                    uint32_t rtp_ts,
                    int field_mode,
                    int64_t pass_start_qpc,
                    int64_t pass_end_qpc,
                    uint32_t pass_base_seq,
                    uint32_t rows_in_pass,
                    uint32_t r_idx_start,
                    uint32_t r_idx_end,
                    const std::atomic<bool>& stop_flag) {
        RtpSocket* sock_a = using_rio_ ? nullptr : ((tid == 0) ? &sock_a_ : extra_socks_a_[tid - 1].get());
        RtpSocket* sock_b = using_rio_ ? nullptr : ((tid == 0)
            ? sock_b_
            : (extra_socks_b_.empty() ? nullptr : extra_socks_b_[tid - 1].get()));
        RioUdpSocket* rio_a = using_rio_ ? rio_socks_a_[tid].get() : nullptr;
        RioUdpSocket* rio_b = (using_rio_ && !rio_socks_b_.empty()) ? rio_socks_b_[tid].get() : nullptr;

        const int64_t active_window_qpc = std::max<int64_t>(0, pass_end_qpc - pass_start_qpc);
        const uint32_t row_base = (field_mode == 1) ? 1u : 0u;
        const uint32_t row_step = (field_mode >= 0) ? 2u : 1u;
        const uint8_t field_bit = (field_mode == 1) ? 0x80 : 0x00;

        const uint32_t slice_rows = r_idx_end - r_idx_start;
        const uint32_t slice_total_pkts = std::max<uint32_t>(1u, pkts_per_line_ * slice_rows);
        uint32_t seq = pass_base_seq + r_idx_start * pkts_per_line_;
        const uint32_t global_last_row = row_base + ((rows_in_pass - 1) * row_step);

        const uint8_t rtp_ts_b0 = static_cast<uint8_t>((rtp_ts >> 24) & 0xFF);
        const uint8_t rtp_ts_b1 = static_cast<uint8_t>((rtp_ts >> 16) & 0xFF);
        const uint8_t rtp_ts_b2 = static_cast<uint8_t>((rtp_ts >> 8) & 0xFF);
        const uint8_t rtp_ts_b3 = static_cast<uint8_t>(rtp_ts & 0xFF);
        const uint8_t ssrc_b0 = static_cast<uint8_t>((cfg_.video_ssrc >> 24) & 0xFF);
        const uint8_t ssrc_b1 = static_cast<uint8_t>((cfg_.video_ssrc >> 16) & 0xFF);
        const uint8_t ssrc_b2 = static_cast<uint8_t>((cfg_.video_ssrc >> 8) & 0xFF);
        const uint8_t ssrc_b3 = static_cast<uint8_t>(cfg_.video_ssrc & 0xFF);

        uint8_t* fallback_pkt = worker_bufs_[tid].data();
        fallback_pkt[0] = 0x80;
        fallback_pkt[4] = rtp_ts_b0; fallback_pkt[5] = rtp_ts_b1; fallback_pkt[6] = rtp_ts_b2; fallback_pkt[7] = rtp_ts_b3;
        fallback_pkt[8] = ssrc_b0;   fallback_pkt[9] = ssrc_b1;   fallback_pkt[10] = ssrc_b2;  fallback_pkt[11] = ssrc_b3;

        uint32_t local_pkt_idx = 0;
        uint64_t slice_bytes = 0;
        uint64_t slice_pkts = 0;
        uint64_t slice_errs = 0;
        uint64_t local_max_jitter_us = 0;

        const double ticks_per_pkt = static_cast<double>(active_window_qpc) / static_cast<double>(slice_total_pkts);
        const double ticks_per_us = static_cast<double>(qpc_freq_.QuadPart) / 1e6;
        const uint32_t pace_batch = using_rio_
            ? ((cfg_.tp_mode == TrafficShapingType::Wide) ? 16u : 4u)
            : ((cfg_.tp_mode == TrafficShapingType::Wide) ? 8u : 2u);
        const double sleep_threshold_us = (cfg_.tp_mode == TrafficShapingType::Wide) ? 2500.0 : 4000.0;

        for (uint32_t ri = r_idx_start; ri < r_idx_end; ++ri) {
            const uint32_t y = row_base + ri * row_step;
            const uint8_t* row_ptr = frame_data + static_cast<size_t>(y) * line_bytes_;
            const uint32_t srd_row = (field_mode >= 0) ? (y / 2u) : y;
            uint32_t pg_offset = 0;

            while (pg_offset < pg_per_line_) {
                if (stop_flag.load(std::memory_order_relaxed)) {
                    if (rio_a) rio_a->flush();
                    if (rio_b) rio_b->flush();
                    return;
                }

                const uint32_t pg_count = std::min<uint32_t>(pg_per_pkt_, pg_per_line_ - pg_offset);
                const uint32_t seg_bytes = pg_count * pg_bytes_;
                const uint32_t pixel_offset = pg_offset * 2;
                const bool is_last = (y == global_last_row) && (pg_offset + pg_count >= pg_per_line_);
                const bool commit_now = ((local_pkt_idx + 1) % pace_batch == 0) || is_last;

                if ((local_pkt_idx % pace_batch) == 0) {
                    const int64_t target_qpc = pass_start_qpc + static_cast<int64_t>(local_pkt_idx * ticks_per_pkt);
                    LARGE_INTEGER now {};
                    QueryPerformanceCounter(&now);
                    if (now.QuadPart < target_qpc) {
                        while (now.QuadPart < target_qpc) {
                            const double rem_us = static_cast<double>(target_qpc - now.QuadPart) / ticks_per_us;
                            if (rem_us > sleep_threshold_us) Sleep(1);
                            else _mm_pause();
                            QueryPerformanceCounter(&now);
                        }
                    } else if (local_pkt_idx > 0) {
                        const uint64_t late_us = static_cast<uint64_t>((now.QuadPart - target_qpc) / ticks_per_us);
                        if (late_us > local_max_jitter_us) local_max_jitter_us = late_us;
                    }
                }

                const uint16_t seq_lo = static_cast<uint16_t>(seq & 0xFFFF);
                const uint16_t seq_hi = static_cast<uint16_t>((seq >> 16) & 0xFFFF);
                const int pkt_len = static_cast<int>(20 + seg_bytes);

                bool ok_a = false;
                bool ok_b = true;
                if (rio_a) {
                    uint8_t* pkt = rio_a->acquire_slot();
                    if (pkt) {
                        pkt[0] = 0x80;
                        pkt[1] = static_cast<uint8_t>((is_last ? 0x80 : 0x00) | (cfg_.video_pt & 0x7F));
                        pkt[2] = static_cast<uint8_t>((seq_lo >> 8) & 0xFF);
                        pkt[3] = static_cast<uint8_t>(seq_lo & 0xFF);
                        pkt[4] = rtp_ts_b0; pkt[5] = rtp_ts_b1; pkt[6] = rtp_ts_b2; pkt[7] = rtp_ts_b3;
                        pkt[8] = ssrc_b0;   pkt[9] = ssrc_b1;   pkt[10] = ssrc_b2;  pkt[11] = ssrc_b3;
                        pkt[12] = static_cast<uint8_t>((seq_hi >> 8) & 0xFF);
                        pkt[13] = static_cast<uint8_t>(seq_hi & 0xFF);
                        pkt[14] = static_cast<uint8_t>((seg_bytes >> 8) & 0xFF);
                        pkt[15] = static_cast<uint8_t>(seg_bytes & 0xFF);
                        pkt[16] = static_cast<uint8_t>(field_bit | ((srd_row >> 8) & 0x7F));
                        pkt[17] = static_cast<uint8_t>(srd_row & 0xFF);
                        pkt[18] = static_cast<uint8_t>((pixel_offset >> 8) & 0x7F);
                        pkt[19] = static_cast<uint8_t>(pixel_offset & 0xFF);
                        std::memcpy(pkt + 20, row_ptr + static_cast<size_t>(pg_offset) * pg_bytes_, seg_bytes);
                        if (rio_b) ok_b = rio_b->send_packet_batched(pkt, pkt_len, commit_now);
                        ok_a = rio_a->enqueue_slot(rio_a->last_slot(), pkt_len, commit_now);
                    }
                } else {
                    fallback_pkt[1] = static_cast<uint8_t>((is_last ? 0x80 : 0x00) | (cfg_.video_pt & 0x7F));
                    fallback_pkt[2] = static_cast<uint8_t>((seq_lo >> 8) & 0xFF);
                    fallback_pkt[3] = static_cast<uint8_t>(seq_lo & 0xFF);
                    fallback_pkt[12] = static_cast<uint8_t>((seq_hi >> 8) & 0xFF);
                    fallback_pkt[13] = static_cast<uint8_t>(seq_hi & 0xFF);
                    fallback_pkt[14] = static_cast<uint8_t>((seg_bytes >> 8) & 0xFF);
                    fallback_pkt[15] = static_cast<uint8_t>(seg_bytes & 0xFF);
                    fallback_pkt[16] = static_cast<uint8_t>(field_bit | ((srd_row >> 8) & 0x7F));
                    fallback_pkt[17] = static_cast<uint8_t>(srd_row & 0xFF);
                    fallback_pkt[18] = static_cast<uint8_t>((pixel_offset >> 8) & 0x7F);
                    fallback_pkt[19] = static_cast<uint8_t>(pixel_offset & 0xFF);
                    std::memcpy(fallback_pkt + 20, row_ptr + static_cast<size_t>(pg_offset) * pg_bytes_, seg_bytes);
                    ok_a = sock_a->send_packet(fallback_pkt, pkt_len);
                    ok_b = (!sock_b || !sock_b->is_open()) ? true : sock_b->send_packet(fallback_pkt, pkt_len);
                }

                if (ok_a) {
                    slice_bytes += static_cast<uint64_t>(pkt_len);
                    ++slice_pkts;
                } else {
                    ++slice_errs;
                }
                if (!ok_b) ++slice_errs;

                ++seq;
                ++local_pkt_idx;
                pg_offset += pg_count;
            }
        }
        if (rio_a) rio_a->flush();
        if (rio_b) rio_b->flush();

        stats_.packets_sent.fetch_add(slice_pkts, std::memory_order_relaxed);
        stats_.bytes_sent.fetch_add(slice_bytes, std::memory_order_relaxed);
        if (slice_errs > 0) stats_.send_errors.fetch_add(slice_errs, std::memory_order_relaxed);

        uint64_t prev = stats_.max_jitter_us.load(std::memory_order_relaxed);
        while (local_max_jitter_us > prev &&
               !stats_.max_jitter_us.compare_exchange_weak(prev, local_max_jitter_us, std::memory_order_relaxed)) {
        }
    }

    const Config& cfg_;
    RtpSocket& sock_a_;
    RtpSocket* sock_b_;
    VideoStats& stats_;

    uint32_t pg_bytes_ = 5;
    uint32_t line_bytes_ = 0;
    uint32_t pkt_payload_ = 1200;
    uint32_t pg_per_line_ = 0;
    uint32_t pg_per_pkt_ = 0;
    uint32_t pkts_per_line_ = 0;
    uint32_t total_pkts_per_frame_ = 0;
    uint32_t seq_ = 0;
    uint32_t num_threads_ = 1;

    std::vector<std::vector<uint8_t>> worker_bufs_;
    std::vector<std::unique_ptr<RtpSocket>> extra_socks_a_;
    std::vector<std::unique_ptr<RtpSocket>> extra_socks_b_;
    std::vector<std::unique_ptr<RioUdpSocket>> rio_socks_a_;
    std::vector<std::unique_ptr<RioUdpSocket>> rio_socks_b_;
    bool using_rio_ = false;
    std::string rio_err_;
    std::vector<std::thread> workers_;

    PassJob job_;
    std::atomic<uint64_t> pass_gen_ {0};
    std::atomic<uint32_t> done_count_ {0};
    std::atomic<bool> workers_stop_ {false};

    LARGE_INTEGER qpc_freq_ {};
};

} // namespace win2110
