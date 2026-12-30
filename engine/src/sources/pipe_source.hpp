#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cstring>
#include <cstdio>

#include <windows.h>

#include "../config.hpp"
#include "../st2110_audio.hpp"

namespace win2110 {

// Reads raw video frames (UYVY or BGRA) from a Windows Named Pipe (with auto-reconnect)
// or directly from stdin (--pipe-stdin).
class VideoPipeSource {
public:
    VideoPipeSource(const Config& cfg)
        : pipe_name_(cfg.video_pipe_name),
          use_stdin_(cfg.pipe_use_stdin),
          pixfmt_(cfg.pipe_pixfmt),
          frame_bytes_(static_cast<size_t>(cfg.width) * cfg.height * (cfg.pipe_pixfmt == PipePixelFormat::BGRA ? 4u : 2u)) {
        front_.assign(frame_bytes_, 0);
        back_.assign(frame_bytes_, 0);
        tmp_.assign(frame_bytes_, 0);
    }

    ~VideoPipeSource() { stop(); }

    void start() {
        stop_flag_.store(false);
        thread_ = std::thread([this] { reader_loop(); });
    }

    void stop() {
        stop_flag_.store(true);
        if (pipe_handle_ != INVALID_HANDLE_VALUE && !use_stdin_) {
            CancelIoEx(pipe_handle_, nullptr);
            // Connect briefly to unblock ConnectNamedPipe if waiting
            std::wstring wp(pipe_name_.begin(), pipe_name_.end());
            HANDLE h = CreateFileW(wp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
        if (thread_.joinable()) thread_.join();
        if (pipe_handle_ != INVALID_HANDLE_VALUE && !use_stdin_) {
            CloseHandle(pipe_handle_);
            pipe_handle_ = INVALID_HANDLE_VALUE;
        }
    }

    // Non-blocking snapshot of latest complete frame
    const uint8_t* latest_frame(bool& has_data) {
        std::lock_guard<std::mutex> lock(mtx_);
        has_data = has_frame_;
        if (has_frame_) {
            std::memcpy(back_.data(), front_.data(), frame_bytes_);
        }
        return back_.data();
    }

    PipePixelFormat pixel_format() const { return pixfmt_; }

private:
    bool read_exact(HANDLE h, uint8_t* dst, size_t n) {
        size_t got = 0;
        while (got < n && !stop_flag_.load(std::memory_order_relaxed)) {
            DWORD chunk = 0;
            DWORD want = static_cast<DWORD>(std::min<size_t>(n - got, 1024 * 1024));
            if (!ReadFile(h, dst + got, want, &chunk, nullptr) || chunk == 0) {
                return false;
            }
            got += chunk;
        }
        return got == n;
    }

    void reader_loop() {
        if (use_stdin_) {
            HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
            while (!stop_flag_.load(std::memory_order_relaxed)) {
                if (!read_exact(h, tmp_.data(), frame_bytes_)) break;
                std::lock_guard<std::mutex> lock(mtx_);
                std::swap(front_, tmp_);
                has_frame_ = true;
            }
            return;
        }

        std::wstring wp(pipe_name_.begin(), pipe_name_.end());
        while (!stop_flag_.load(std::memory_order_relaxed)) {
            pipe_handle_ = CreateNamedPipeW(
                wp.c_str(),
                PIPE_ACCESS_INBOUND,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1,
                0,
                static_cast<DWORD>(std::min<size_t>(frame_bytes_, 4 * 1024 * 1024)),
                0,
                nullptr
            );
            if (pipe_handle_ == INVALID_HANDLE_VALUE) {
                Sleep(200);
                continue;
            }

            BOOL connected = ConnectNamedPipe(pipe_handle_, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (connected && !stop_flag_.load(std::memory_order_relaxed)) {
                while (!stop_flag_.load(std::memory_order_relaxed)) {
                    if (!read_exact(pipe_handle_, tmp_.data(), frame_bytes_)) break;
                    std::lock_guard<std::mutex> lock(mtx_);
                    std::swap(front_, tmp_);
                    has_frame_ = true;
                }
            }

            DisconnectNamedPipe(pipe_handle_);
            CloseHandle(pipe_handle_);
            pipe_handle_ = INVALID_HANDLE_VALUE;
        }
    }

    std::string pipe_name_;
    bool use_stdin_;
    PipePixelFormat pixfmt_;
    size_t frame_bytes_;

    std::mutex mtx_;
    std::vector<uint8_t> front_;
    std::vector<uint8_t> back_;
    std::vector<uint8_t> tmp_;
    bool has_frame_ = false;

    std::atomic<bool> stop_flag_ {false};
    std::thread thread_;
    HANDLE pipe_handle_ = INVALID_HANDLE_VALUE;
};

// Reads raw 48 kHz float32 interleaved PCM from \\.\pipe\win2110_audio into AudioRingBuffer
class AudioPipeSource {
public:
    AudioPipeSource(const std::string& pipe_name, uint32_t channels, AudioRingBuffer& ring)
        : pipe_name_(pipe_name), channels_(channels), ring_(ring) {}

    ~AudioPipeSource() { stop(); }

    void start() {
        stop_flag_.store(false);
        thread_ = std::thread([this] { reader_loop(); });
    }

    void stop() {
        stop_flag_.store(true);
        if (pipe_handle_ != INVALID_HANDLE_VALUE) {
            CancelIoEx(pipe_handle_, nullptr);
            std::wstring wp(pipe_name_.begin(), pipe_name_.end());
            HANDLE h = CreateFileW(wp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
        if (thread_.joinable()) thread_.join();
        if (pipe_handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_handle_);
            pipe_handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    void reader_loop() {
        std::wstring wp(pipe_name_.begin(), pipe_name_.end());
        const size_t chunk_frames = 256;
        const size_t frame_bytes = static_cast<size_t>(channels_) * sizeof(float);
        std::vector<float> buf(chunk_frames * channels_);

        while (!stop_flag_.load(std::memory_order_relaxed)) {
            pipe_handle_ = CreateNamedPipeW(
                wp.c_str(),
                PIPE_ACCESS_INBOUND,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1, 0, 65536, 0, nullptr
            );
            if (pipe_handle_ == INVALID_HANDLE_VALUE) {
                Sleep(200);
                continue;
            }
            BOOL connected = ConnectNamedPipe(pipe_handle_, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (connected && !stop_flag_.load(std::memory_order_relaxed)) {
                size_t carry = 0;
                uint8_t* raw = reinterpret_cast<uint8_t*>(buf.data());
                while (!stop_flag_.load(std::memory_order_relaxed)) {
                    DWORD got = 0;
                    DWORD want = static_cast<DWORD>(buf.size() * sizeof(float) - carry);
                    if (!ReadFile(pipe_handle_, raw + carry, want, &got, nullptr) || got == 0) break;
                    size_t total = carry + got;
                    size_t frames = total / frame_bytes;
                    if (frames > 0) {
                        ring_.push_frames(buf.data(), frames);
                    }
                    carry = total - frames * frame_bytes;
                    if (carry > 0) {
                        std::memmove(raw, raw + frames * frame_bytes, carry);
                    }
                }
            }
            DisconnectNamedPipe(pipe_handle_);
            CloseHandle(pipe_handle_);
            pipe_handle_ = INVALID_HANDLE_VALUE;
        }
    }

    std::string pipe_name_;
    uint32_t channels_;
    AudioRingBuffer& ring_;
    std::atomic<bool> stop_flag_ {false};
    std::thread thread_;
    HANDLE pipe_handle_ = INVALID_HANDLE_VALUE;
};

} // namespace win2110
