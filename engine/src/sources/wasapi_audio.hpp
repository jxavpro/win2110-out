#pragma once

#include <cstdint>
#include <vector>
#include <thread>
#include <atomic>
#include <string>
#include <algorithm>
#include <cstring>

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>

#include "../st2110_audio.hpp"

namespace win2110 {

class WasapiLoopbackSource {
public:
    WasapiLoopbackSource(uint32_t target_rate, uint32_t target_channels, AudioRingBuffer& ring)
        : target_rate_(target_rate), target_channels_(target_channels), ring_(ring) {}

    ~WasapiLoopbackSource() { stop(); }

    void start() {
        stop_flag_.store(false);
        thread_ = std::thread([this] { capture_loop(); });
    }

    void stop() {
        stop_flag_.store(true);
        if (thread_.joinable()) thread_.join();
    }

    const std::string& last_error() const { return last_error_; }

private:
    void capture_loop() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool did_com = SUCCEEDED(hr);

        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioCaptureClient* capture = nullptr;
        WAVEFORMATEX* pwfx = nullptr;

        auto cleanup = [&] {
            if (client) client->Stop();
            if (pwfx) CoTaskMemFree(pwfx);
            if (capture) capture->Release();
            if (client) client->Release();
            if (device) device->Release();
            if (enumerator) enumerator->Release();
            if (did_com) CoUninitialize();
        };

        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr)) { last_error_ = "MMDeviceEnumerator failed"; cleanup(); return; }

        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) { last_error_ = "GetDefaultAudioEndpoint failed"; cleanup(); return; }

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) { last_error_ = "IAudioClient Activate failed"; cleanup(); return; }

        hr = client->GetMixFormat(&pwfx);
        if (FAILED(hr) || !pwfx) { last_error_ = "GetMixFormat failed"; cleanup(); return; }

        const uint32_t src_rate = pwfx->nSamplesPerSec;
        const uint32_t src_ch = pwfx->nChannels;
        bool is_float = (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
        if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pwfx->cbSize >= 22) {
            auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(pwfx);
            is_float = (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0);
        }
        const uint32_t bits = pwfx->wBitsPerSample;

        // 40 ms buffer duration
        REFERENCE_TIME hns_buf = 400000;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                hns_buf, 0, pwfx, nullptr);
        if (FAILED(hr)) { last_error_ = "IAudioClient Initialize loopback failed"; cleanup(); return; }

        hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture));
        if (FAILED(hr)) { last_error_ = "GetService IAudioCaptureClient failed"; cleanup(); return; }

        hr = client->Start();
        if (FAILED(hr)) { last_error_ = "IAudioClient Start failed"; cleanup(); return; }

        std::vector<float> src_frames;
        std::vector<float> dst_frames;
        const double rate_ratio = static_cast<double>(src_rate) / static_cast<double>(target_rate_);
        double resample_pos = 0.0;

        while (!stop_flag_.load(std::memory_order_relaxed)) {
            UINT32 packet_frames = 0;
            hr = capture->GetNextPacketSize(&packet_frames);
            if (FAILED(hr)) break;

            if (packet_frames == 0) {
                Sleep(2);
                continue;
            }

            while (packet_frames > 0 && !stop_flag_.load(std::memory_order_relaxed)) {
                BYTE* pdata = nullptr;
                UINT32 frames_avail = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&pdata, &frames_avail, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                src_frames.resize(static_cast<size_t>(frames_avail) * target_channels_);

                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    std::fill(src_frames.begin(), src_frames.end(), 0.0f);
                } else {
                    for (UINT32 f = 0; f < frames_avail; ++f) {
                        for (uint32_t c = 0; c < target_channels_; ++c) {
                            uint32_t sc = (c < src_ch) ? c : (src_ch > 0 ? c % src_ch : 0);
                            float sample = 0.0f;
                            if (is_float && bits == 32) {
                                const float* pf = reinterpret_cast<const float*>(pdata);
                                sample = pf[f * src_ch + sc];
                            } else if (!is_float && bits == 16) {
                                const int16_t* ps = reinterpret_cast<const int16_t*>(pdata);
                                sample = static_cast<float>(ps[f * src_ch + sc]) / 32768.0f;
                            } else if (!is_float && bits == 32) {
                                const int32_t* ps = reinterpret_cast<const int32_t*>(pdata);
                                sample = static_cast<float>(ps[f * src_ch + sc]) / 2147483648.0f;
                            }
                            src_frames[f * target_channels_ + c] = std::clamp(sample, -1.0f, 1.0f);
                        }
                    }
                }

                capture->ReleaseBuffer(frames_avail);

                if (src_rate == target_rate_) {
                    ring_.push_frames(src_frames.data(), frames_avail);
                } else {
                    // Simple linear resampler to 48 kHz
                    dst_frames.clear();
                    while (resample_pos + 1.0 < static_cast<double>(frames_avail)) {
                        size_t i0 = static_cast<size_t>(resample_pos);
                        float frac = static_cast<float>(resample_pos - static_cast<double>(i0));
                        size_t i1 = i0 + 1;
                        for (uint32_t c = 0; c < target_channels_; ++c) {
                            float a = src_frames[i0 * target_channels_ + c];
                            float b = src_frames[i1 * target_channels_ + c];
                            dst_frames.push_back(a + (b - a) * frac);
                        }
                        resample_pos += rate_ratio;
                    }
                    resample_pos -= static_cast<double>(frames_avail);
                    if (resample_pos < 0.0) resample_pos = 0.0;
                    if (!dst_frames.empty()) {
                        ring_.push_frames(dst_frames.data(), dst_frames.size() / target_channels_);
                    }
                }

                hr = capture->GetNextPacketSize(&packet_frames);
                if (FAILED(hr)) break;
            }
        }

        cleanup();
    }

    uint32_t target_rate_;
    uint32_t target_channels_;
    AudioRingBuffer& ring_;
    std::atomic<bool> stop_flag_ {false};
    std::thread thread_;
    std::string last_error_;
};

} // namespace win2110
