#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <cmath>

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include "../gpu_converter.hpp"

namespace win2110 {

struct MonitorInfo {
    int index = 0;
    std::string adapter_name;
    std::string output_name;
    uint32_t width = 0;
    uint32_t height = 0;
    int left = 0;
    int top = 0;
};

inline std::string wide_to_utf8_dxgi(const wchar_t* ws) {
    if (!ws) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), n, nullptr, nullptr);
    return s;
}

inline BOOL CALLBACK gdi_mon_enum_cb(HMONITOR hmon, HDC, LPRECT, LPARAM lparam) {
    auto* list = reinterpret_cast<std::vector<MonitorInfo>*>(lparam);
    MONITORINFOEXW mi {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hmon, &mi)) {
        MonitorInfo info;
        info.index = static_cast<int>(list->size());
        info.adapter_name = "GDI";
        info.output_name = wide_to_utf8_dxgi(mi.szDevice);
        info.left = mi.rcMonitor.left;
        info.top = mi.rcMonitor.top;
        info.width = static_cast<uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
        info.height = static_cast<uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
        list->push_back(std::move(info));
    }
    return TRUE;
}

inline std::vector<MonitorInfo> enumerate_monitors() {
    std::vector<MonitorInfo> list;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        int idx = 0;
        for (UINT a = 0;; ++a) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 adesc {};
            adapter->GetDesc1(&adesc);
            std::string aname = wide_to_utf8_dxgi(adesc.Description);

            for (UINT o = 0;; ++o) {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC odesc {};
                output->GetDesc(&odesc);
                if (!odesc.AttachedToDesktop) continue;

                MonitorInfo mi;
                mi.index = idx++;
                mi.adapter_name = aname;
                mi.output_name = wide_to_utf8_dxgi(odesc.DeviceName);
                mi.left = odesc.DesktopCoordinates.left;
                mi.top = odesc.DesktopCoordinates.top;
                mi.width = static_cast<uint32_t>(odesc.DesktopCoordinates.right - odesc.DesktopCoordinates.left);
                mi.height = static_cast<uint32_t>(odesc.DesktopCoordinates.bottom - odesc.DesktopCoordinates.top);
                list.push_back(std::move(mi));
            }
        }
    }

    // Fallback to Win32 EnumDisplayMonitors (handles RDP / virtual / mirror displays)
    if (list.empty()) {
        EnumDisplayMonitors(nullptr, nullptr, gdi_mon_enum_cb, reinterpret_cast<LPARAM>(&list));
    }
    return list;
}

class ScreenSource {
public:
    ScreenSource() = default;
    ~ScreenSource() { release(); }

    bool init(int monitor_index, bool capture_cursor, std::string& err_out) {
        release();
        monitor_index_ = monitor_index;
        capture_cursor_ = capture_cursor;

        // Try DXGI first (fast GPU duplication); automatically fall back to GDI BitBlt on failure
        std::string dxgi_err;
        if (init_dxgi(monitor_index, dxgi_err)) {
            use_gdi_ = false;
            return true;
        }

        // Fall back to GDI BitBlt (works on hybrid GPUs, RDP, VMs, HDR, etc.)
        std::string gdi_err;
        if (init_gdi(monitor_index, gdi_err)) {
            use_gdi_ = true;
            err_out = "DXGI unavailable (" + dxgi_err + ") — using GDI fallback (" +
                      std::to_string(width_) + "x" + std::to_string(height_) + ")";
            return true;
        }

        err_out = "DXGI failed (" + dxgi_err + "); GDI fallback failed (" + gdi_err + ")";
        return false;
    }

    const uint8_t* grab_frame(std::string& warn_out) {
        if (use_gdi_) {
            return grab_gdi();
        }

        if (!dupl_) {
            std::string err;
            if (!init(monitor_index_, capture_cursor_, err)) {
                warn_out = err;
                return bgra_.empty() ? nullptr : bgra_.data();
            }
            if (use_gdi_) {
                return grab_gdi();
            }
        }

        DXGI_OUTDUPL_FRAME_INFO fi {};
        Microsoft::WRL::ComPtr<IDXGIResource> res;
        HRESULT hr = dupl_->AcquireNextFrame(0, &fi, &res);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            return bgra_.data();
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            release_dxgi();
            std::string err;
            if (!init(monitor_index_, capture_cursor_, err)) {
                warn_out = "Screen reinit failed: " + err;
            }
            return use_gdi_ ? grab_gdi() : bgra_.data();
        }
        if (FAILED(hr)) {
            return bgra_.data();
        }

        if (fi.TotalMetadataBufferSize > 0 || fi.LastPresentTime.QuadPart != 0 || !has_frame_) {
            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex))) {
                D3D11_TEXTURE2D_DESC src_desc {};
                tex->GetDesc(&src_desc);

                // Recreate staging texture if desktop format changed (e.g. HDR enabled/disabled)
                if (!staging_ || staging_format_ != src_desc.Format ||
                    staging_w_ != src_desc.Width || staging_h_ != src_desc.Height) {
                    staging_.Reset();
                    D3D11_TEXTURE2D_DESC tdesc {};
                    tdesc.Width = src_desc.Width;
                    tdesc.Height = src_desc.Height;
                    tdesc.MipLevels = 1;
                    tdesc.ArraySize = 1;
                    tdesc.Format = src_desc.Format;
                    tdesc.SampleDesc.Count = 1;
                    tdesc.Usage = D3D11_USAGE_STAGING;
                    tdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    if (SUCCEEDED(device_->CreateTexture2D(&tdesc, nullptr, &staging_))) {
                        staging_format_ = src_desc.Format;
                        staging_w_ = src_desc.Width;
                        staging_h_ = src_desc.Height;
                        width_ = src_desc.Width;
                        height_ = src_desc.Height;
                        bgra_.assign(static_cast<size_t>(width_) * height_ * 4, 0);
                    }
                }

                if (staging_) {
                    context_->CopyResource(staging_.Get(), tex.Get());
                    D3D11_MAPPED_SUBRESOURCE map {};
                    if (SUCCEEDED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                        copy_to_bgra(static_cast<const uint8_t*>(map.pData), map.RowPitch, staging_format_);
                        context_->Unmap(staging_.Get(), 0);
                        has_frame_ = true;
                        ++frame_seq_;
                    }
                }
            }
        }

        dupl_->ReleaseFrame();
        return bgra_.data();
    }

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool is_gdi_fallback() const { return use_gdi_; }
    bool is_gpu_convert_ready() const { return gpu_conv_.is_ready() && !use_gdi_; }
    uint64_t frame_seq() const { return frame_seq_; }

    // Configure D3D11 compute shader for GPU bilinear scale + YCbCr 4:2:2 8/10-bit or IP10 10:8 packing
    bool init_gpu_converter(uint32_t out_w, uint32_t out_h, uint32_t bit_depth, bool bt601, std::string& info_out, bool ip10 = false) {
        if (use_gdi_ || !device_ || !context_) {
            info_out = "GDI mode active (CPU conversion)";
            return false;
        }
        if (gpu_conv_.init(device_.Get(), context_.Get(), out_w, out_h, bit_depth, bt601, info_out, ip10)) {
            info_out = "GPU compute shader active (" + std::to_string(out_w) + "x" + std::to_string(out_h) +
                       (ip10 ? " Blackmagic IP10 10:8 " : (" " + std::to_string(bit_depth) + "-bit ")) +
                       (bt601 ? "BT.601" : "BT.709") + ")";
            return true;
        }
        return false;
    }

    // Grab latest DXGI frame and run GPU compute shader directly into dst_packed (zero CPU color math!)
    bool grab_packed_gpu(uint8_t* dst_packed, bool& updated, std::string& warn_out) {
        updated = false;
        if (use_gdi_ || !dupl_ || !gpu_conv_.is_ready()) return false;

        DXGI_OUTDUPL_FRAME_INFO fi {};
        Microsoft::WRL::ComPtr<IDXGIResource> res;
        HRESULT hr = dupl_->AcquireNextFrame(0, &fi, &res);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            return true; // No change; caller keeps previous packed buffer
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            release_dxgi();
            std::string err;
            if (!init(monitor_index_, capture_cursor_, err)) {
                warn_out = "Screen reinit failed: " + err;
            }
            return false;
        }
        if (FAILED(hr)) return true;

        bool ok = true;
        if (fi.TotalMetadataBufferSize > 0 || fi.LastPresentTime.QuadPart != 0 || !has_frame_) {
            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex))) {
                D3D11_TEXTURE2D_DESC desc {};
                tex->GetDesc(&desc);
                // Convert directly on GPU from the acquired desktop texture (async double-buffered staging)
                bool wrote = false;
                ok = gpu_conv_.convert(tex.Get(), desc.Format, dst_packed, wrote);
                if (ok && wrote) {
                    has_frame_ = true;
                    updated = true;
                    ++frame_seq_;
                }
            }
        }
        dupl_->ReleaseFrame();
        return ok;
    }

    void release() {
        release_dxgi();
        release_gdi();
    }

private:
    bool init_dxgi(int monitor_index, std::string& err_out) {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr)) {
            err_out = "CreateDXGIFactory1 failed: " + hr_text(hr);
            return false;
        }

        Microsoft::WRL::ComPtr<IDXGIAdapter1> chosen_adapter;
        Microsoft::WRL::ComPtr<IDXGIOutput> chosen_output;
        int idx = 0;

        for (UINT a = 0; !chosen_output; ++a) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT o = 0;; ++o) {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC odesc {};
                output->GetDesc(&odesc);
                if (!odesc.AttachedToDesktop) continue;
                if (idx == monitor_index) {
                    chosen_adapter = adapter;
                    chosen_output = output;
                    mon_left_ = odesc.DesktopCoordinates.left;
                    mon_top_ = odesc.DesktopCoordinates.top;
                    break;
                }
                ++idx;
            }
        }

        if (!chosen_output) {
            err_out = "Monitor index " + std::to_string(monitor_index) + " not found via DXGI";
            return false;
        }

        D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL fl {};
        hr = D3D11CreateDevice(
            chosen_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 4, D3D11_SDK_VERSION,
            &device_, &fl, &context_
        );
        if (FAILED(hr)) {
            err_out = "D3D11CreateDevice failed: " + hr_text(hr);
            return false;
        }

        // Prefer IDXGIOutput5::DuplicateOutput1 requesting BGRA8 (avoids HDR float/10-bit mismatch!)
        Microsoft::WRL::ComPtr<IDXGIOutput5> output5;
        if (SUCCEEDED(chosen_output.As(&output5))) {
            DXGI_FORMAT fmts[] = {
                DXGI_FORMAT_B8G8R8A8_UNORM,
                DXGI_FORMAT_R10G10B10A2_UNORM,
                DXGI_FORMAT_R16G16B16A16_FLOAT
            };
            hr = output5->DuplicateOutput1(device_.Get(), 0, 3, fmts, &dupl_);
        } else {
            hr = E_NOINTERFACE;
        }

        if (FAILED(hr)) {
            Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
            hr = chosen_output.As(&output1);
            if (FAILED(hr)) {
                err_out = "IDXGIOutput1 unavailable: " + hr_text(hr);
                release_dxgi();
                return false;
            }
            hr = output1->DuplicateOutput(device_.Get(), &dupl_);
            if (FAILED(hr)) {
                err_out = "DuplicateOutput failed: " + hr_text(hr);
                release_dxgi();
                return false;
            }
        }

        DXGI_OUTDUPL_DESC ddesc {};
        dupl_->GetDesc(&ddesc);
        width_ = ddesc.ModeDesc.Width;
        height_ = ddesc.ModeDesc.Height;
        bgra_.assign(static_cast<size_t>(width_) * height_ * 4, 0);
        return true;
    }

    bool init_gdi(int monitor_index, std::string& err_out) {
        std::vector<MonitorInfo> mons;
        EnumDisplayMonitors(nullptr, nullptr, gdi_mon_enum_cb, reinterpret_cast<LPARAM>(&mons));
        if (mons.empty()) {
            err_out = "EnumDisplayMonitors returned 0 monitors";
            return false;
        }
        int idx = std::clamp(monitor_index, 0, static_cast<int>(mons.size()) - 1);
        mon_left_ = mons[idx].left;
        mon_top_ = mons[idx].top;
        width_ = mons[idx].width;
        height_ = mons[idx].height;
        if (width_ == 0 || height_ == 0) {
            err_out = "Invalid monitor dimensions";
            return false;
        }

        screen_dc_ = GetDC(nullptr);
        if (!screen_dc_) {
            err_out = "GetDC(nullptr) failed";
            return false;
        }
        mem_dc_ = CreateCompatibleDC(screen_dc_);
        if (!mem_dc_) {
            err_out = "CreateCompatibleDC failed";
            release_gdi();
            return false;
        }

        BITMAPINFO bmi {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(width_);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(height_); // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        dib_ = CreateDIBSection(screen_dc_, &bmi, DIB_RGB_COLORS, &dib_bits_, nullptr, 0);
        if (!dib_ || !dib_bits_) {
            err_out = "CreateDIBSection failed";
            release_gdi();
            return false;
        }
        old_obj_ = SelectObject(mem_dc_, dib_);
        bgra_.assign(static_cast<size_t>(width_) * height_ * 4, 0);
        return true;
    }

    const uint8_t* grab_gdi() {
        if (!screen_dc_ || !mem_dc_ || !dib_bits_) return bgra_.data();
        BitBlt(mem_dc_, 0, 0, static_cast<int>(width_), static_cast<int>(height_),
               screen_dc_, mon_left_, mon_top_, SRCCOPY | CAPTUREBLT);
        has_frame_ = true;
        ++frame_seq_;
        return static_cast<const uint8_t*>(dib_bits_);
    }

    void copy_to_bgra(const uint8_t* src, UINT row_pitch, DXGI_FORMAT fmt) {
        if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM) {
            const uint32_t rb = width_ * 4;
            for (uint32_t y = 0; y < height_; ++y) {
                std::memcpy(bgra_.data() + static_cast<size_t>(y) * rb,
                            src + static_cast<size_t>(y) * row_pitch, rb);
            }
        } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
            for (uint32_t y = 0; y < height_; ++y) {
                const uint32_t* srow = reinterpret_cast<const uint32_t*>(src + static_cast<size_t>(y) * row_pitch);
                uint8_t* drow = bgra_.data() + static_cast<size_t>(y) * (width_ * 4);
                for (uint32_t x = 0; x < width_; ++x) {
                    uint32_t v = srow[x];
                    drow[x * 4 + 2] = static_cast<uint8_t>((v >> 2) & 0xFF);         // R
                    drow[x * 4 + 1] = static_cast<uint8_t>((v >> 12) & 0xFF);        // G
                    drow[x * 4 + 0] = static_cast<uint8_t>((v >> 22) & 0xFF);        // B
                    drow[x * 4 + 3] = 255;
                }
            }
        } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            for (uint32_t y = 0; y < height_; ++y) {
                const uint16_t* srow = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(y) * row_pitch);
                uint8_t* drow = bgra_.data() + static_cast<size_t>(y) * (width_ * 4);
                for (uint32_t x = 0; x < width_; ++x) {
                    auto f16_to_u8 = [](uint16_t h) -> uint8_t {
                        uint32_t exp = (h >> 10) & 0x1F;
                        uint32_t mant = h & 0x3FF;
                        uint32_t sign = (h >> 15) & 1;
                        if (sign || exp == 0) return 0;
                        float f = std::ldexp(1.0f + mant / 1024.0f, static_cast<int>(exp) - 15);
                        // Simple linear->sRGB-approx clamp for HDR desktop readability
                        f = std::clamp(f, 0.0f, 1.0f);
                        f = std::pow(f, 1.0f / 2.2f);
                        return static_cast<uint8_t>(std::lround(f * 255.0f));
                    };
                    drow[x * 4 + 2] = f16_to_u8(srow[x * 4 + 0]); // R
                    drow[x * 4 + 1] = f16_to_u8(srow[x * 4 + 1]); // G
                    drow[x * 4 + 0] = f16_to_u8(srow[x * 4 + 2]); // B
                    drow[x * 4 + 3] = 255;
                }
            }
        }
    }

    void release_dxgi() {
        gpu_conv_.release();
        dupl_.Reset();
        staging_.Reset();
        context_.Reset();
        device_.Reset();
        staging_format_ = DXGI_FORMAT_UNKNOWN;
    }

    void release_gdi() {
        if (mem_dc_ && old_obj_) { SelectObject(mem_dc_, old_obj_); old_obj_ = nullptr; }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; dib_bits_ = nullptr; }
        if (mem_dc_) { DeleteDC(mem_dc_); mem_dc_ = nullptr; }
        if (screen_dc_) { ReleaseDC(nullptr, screen_dc_); screen_dc_ = nullptr; }
    }

    static std::string hr_text(HRESULT hr) {
        char buf[64];
        const char* hint = "";
        switch (hr) {
            case 0x887A0004L: hint = " DXGI_ERROR_UNSUPPORTED (hybrid GPU/RDP/VM)"; break;
            case 0x80070005L: hint = " E_ACCESSDENIED (locked desktop/UAC/session)"; break;
            case 0x887A0022L: hint = " DXGI_ERROR_NOT_CURRENTLY_AVAILABLE (max 4 apps)"; break;
            case 0x887A0001L: hint = " DXGI_ERROR_INVALID_CALL"; break;
            default: break;
        }
        std::snprintf(buf, sizeof(buf), "0x%08lX%s", static_cast<unsigned long>(hr), hint);
        return buf;
    }

    int monitor_index_ = 0;
    bool capture_cursor_ = true;
    bool use_gdi_ = false;
    int mon_left_ = 0;
    int mon_top_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool has_frame_ = false;
    uint64_t frame_seq_ = 0;

    // DXGI
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dupl_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    GpuYuvConverter gpu_conv_;
    DXGI_FORMAT staging_format_ = DXGI_FORMAT_UNKNOWN;
    UINT staging_w_ = 0;
    UINT staging_h_ = 0;

    // GDI fallback
    HDC screen_dc_ = nullptr;
    HDC mem_dc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ old_obj_ = nullptr;
    void* dib_bits_ = nullptr;

    std::vector<uint8_t> bgra_;
};

} // namespace win2110
