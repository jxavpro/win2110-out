#pragma once

#include <cstdint>
#include <string>
#include <cstring>
#include <algorithm>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

namespace win2110 {

// D3D11 Compute Shader converter:
//   Input:  Any DXGI desktop texture (B8G8R8A8_UNORM, R10G10B10A2_UNORM, R16G16B16A16_FLOAT)
//   Stage:  GPU bilinear scale + BT.709 / BT.601 narrow-range RGB -> YCbCr 4:2:2
//   Output: Directly packed ST 2110-20 bytes in an RWByteAddressBuffer (8-bit UYVY or 10-bit RFC 4175)
//   Readback: Only 2 bytes/px (8-bit) or 2.5 bytes/px (10-bit) instead of 4 bytes/px BGRA!
class GpuYuvConverter {
public:
    bool init(ID3D11Device* device,
              ID3D11DeviceContext* context,
              uint32_t out_width,
              uint32_t out_height,
              uint32_t bit_depth,
              bool bt601,
              std::string& err_out,
              bool ip10 = false) {
        release();
        if (!device || !context) { err_out = "Null D3D11 device/context"; return false; }
        if (!ip10 && bit_depth == 10 && (out_width % 8) != 0) {
            err_out = "GPU compute 10-bit raw requires width divisible by 8 (using CPU path)";
            return false;
        }
        if ((out_width % 2) != 0) {
            err_out = "GPU compute requires even width";
            return false;
        }

        device_ = device;
        context_ = context;
        out_w_ = out_width;
        out_h_ = out_height;
        bit_depth_ = ip10 ? 10 : bit_depth;
        ip10_ = ip10;
        bt601_ = bt601;

        line_bytes_ = (out_w_ / 2u) * ((bit_depth_ == 10 && !ip10_) ? 5u : 4u);
        total_bytes_ = static_cast<size_t>(line_bytes_) * out_h_;

        // Bilinear sampler for crisp GPU scaling
        D3D11_SAMPLER_DESC sdesc {};
        sdesc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sdesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sdesc.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device_->CreateSamplerState(&sdesc, &sampler_))) {
            err_out = "CreateSamplerState failed";
            return false;
        }

        // Constant buffer (16-byte aligned)
        D3D11_BUFFER_DESC cbdesc {};
        cbdesc.ByteWidth = 32;
        cbdesc.Usage = D3D11_USAGE_DYNAMIC;
        cbdesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbdesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&cbdesc, nullptr, &cb_))) {
            err_out = "CreateBuffer CB failed";
            return false;
        }

        // Output UAV raw buffer (exact ST 2110-20 packed frame)
        D3D11_BUFFER_DESC odesc {};
        odesc.ByteWidth = static_cast<UINT>(total_bytes_);
        odesc.Usage = D3D11_USAGE_DEFAULT;
        odesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        odesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(device_->CreateBuffer(&odesc, nullptr, &gpu_out_))) {
            err_out = "CreateBuffer UAV output failed";
            return false;
        }

        D3D11_UNORDERED_ACCESS_VIEW_DESC udesc {};
        udesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        udesc.Format = DXGI_FORMAT_R32_TYPELESS;
        udesc.Buffer.FirstElement = 0;
        udesc.Buffer.NumElements = static_cast<UINT>(total_bytes_ / 4);
        udesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(device_->CreateUnorderedAccessView(gpu_out_.Get(), &udesc, &uav_))) {
            err_out = "CreateUnorderedAccessView failed";
            return false;
        }

        // Double-buffered async staging readback (pipelined: read frame N-1 while GPU copies frame N!)
        D3D11_BUFFER_DESC stdesc {};
        stdesc.ByteWidth = static_cast<UINT>(total_bytes_);
        stdesc.Usage = D3D11_USAGE_STAGING;
        stdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int i = 0; i < 2; ++i) {
            if (FAILED(device_->CreateBuffer(&stdesc, nullptr, &staging_[i]))) {
                err_out = "CreateBuffer staging failed";
                return false;
            }
        }
        stage_idx_ = 0;
        has_pending_stage_ = false;

        // Compile HLSL compute shader
        const char* hlsl = R"(
Texture2D<float4> gInput : register(t0);
SamplerState gLinear : register(s0);
RWByteAddressBuffer gOutput : register(u0);

cbuffer Params : register(b0) {
    uint gOutW;
    uint gOutH;
    uint gLineBytes;
    uint gFlags; // bit0: bt601, bit1: hdrLinear (R16F)
};

float3 readRgb(float2 uv) {
    float3 c = gInput.SampleLevel(gLinear, uv, 0).rgb;
    if ((gFlags & 2u) != 0u) {
        c = clamp(c, 0.0, 1.0);
        c = pow(max(c, 0.0), 1.0 / 2.2);
    }
    return clamp(c, 0.0, 1.0);
}

void rgbToYCbCr(float3 rgb, out float y, out float cb, out float cr) {
    if ((gFlags & 1u) != 0u) {
        // BT.601 narrow range [16..235 / 16..240]
        y  = 16.0  + 219.0 * ( 0.299000 * rgb.r + 0.587000 * rgb.g + 0.114000 * rgb.b);
        cb = 128.0 + 224.0 * (-0.168736 * rgb.r - 0.331264 * rgb.g + 0.500000 * rgb.b);
        cr = 128.0 + 224.0 * ( 0.500000 * rgb.r - 0.418688 * rgb.g - 0.081312 * rgb.b);
    } else {
        // BT.709 narrow range [16..235 / 16..240]
        y  = 16.0  + 219.0 * ( 0.212600 * rgb.r + 0.715200 * rgb.g + 0.072200 * rgb.b);
        cb = 128.0 + 224.0 * (-0.114572 * rgb.r - 0.385428 * rgb.g + 0.500000 * rgb.b);
        cr = 128.0 + 224.0 * ( 0.500000 * rgb.r - 0.454153 * rgb.g - 0.045847 * rgb.b);
    }
}

void packPgroup10(uint cb, uint y0, uint cr, uint y1, out uint b0, out uint b1, out uint b2, out uint b3, out uint b4) {
    b0 = (cb >> 2) & 0xFFu;
    b1 = ((cb & 0x03u) << 6) | ((y0 >> 4) & 0x3Fu);
    b2 = ((y0 & 0x0Fu) << 4) | ((cr >> 6) & 0x0Fu);
    b3 = ((cr & 0x3Fu) << 2) | ((y1 >> 8) & 0x03u);
    b4 = y1 & 0xFFu;
}

// 8-bit UYVY: 1 thread = 2 pixels = 1 uint32 (4 bytes)
[numthreads(16, 16, 1)]
void CS8(uint3 dtid : SV_DispatchThreadID) {
    uint pgX = dtid.x;
    uint y = dtid.y;
    if (pgX >= (gOutW >> 1) || y >= gOutH) return;

    float invW = 1.0 / (float)gOutW;
    float v = ((float)y + 0.5) / (float)gOutH;
    float3 c0 = readRgb(float2(((float)(pgX * 2) + 0.5) * invW, v));
    float3 c1 = readRgb(float2(((float)(pgX * 2 + 1) + 0.5) * invW, v));

    float y0, cb0, cr0, y1, cb1, cr1;
    rgbToYCbCr(c0, y0, cb0, cr0);
    rgbToYCbCr(c1, y1, cb1, cr1);

    uint iy0 = (uint)clamp(round(y0), 16.0, 235.0);
    uint iy1 = (uint)clamp(round(y1), 16.0, 235.0);
    uint icb = (uint)clamp(round(0.5 * (cb0 + cb1)), 16.0, 240.0);
    uint icr = (uint)clamp(round(0.5 * (cr0 + cr1)), 16.0, 240.0);

    uint word = icb | (iy0 << 8) | (icr << 16) | (iy1 << 24);
    gOutput.Store(y * gLineBytes + pgX * 4u, word);
}

// 10-bit RFC 4175: 1 thread = 8 pixels (4 pgroups = 20 bytes = 5 uint32s)
[numthreads(8, 16, 1)]
void CS10(uint3 dtid : SV_DispatchThreadID) {
    uint grpX = dtid.x;
    uint y = dtid.y;
    if (grpX >= (gOutW >> 3) || y >= gOutH) return;

    float invW = 1.0 / (float)gOutW;
    float v = ((float)y + 0.5) / (float)gOutH;
    uint bytes[20];

    [unroll]
    for (uint i = 0; i < 4; ++i) {
        uint x0 = grpX * 8u + i * 2u;
        float3 c0 = readRgb(float2(((float)x0 + 0.5) * invW, v));
        float3 c1 = readRgb(float2(((float)(x0 + 1u) + 0.5) * invW, v));

        float y0, cb0, cr0, y1, cb1, cr1;
        rgbToYCbCr(c0, y0, cb0, cr0);
        rgbToYCbCr(c1, y1, cb1, cr1);

        uint iy0 = (uint)clamp(round(y0 * 4.0), 64.0, 940.0);
        uint iy1 = (uint)clamp(round(y1 * 4.0), 64.0, 940.0);
        uint icb = (uint)clamp(round(0.5 * (cb0 + cb1) * 4.0), 64.0, 960.0);
        uint icr = (uint)clamp(round(0.5 * (cr0 + cr1) * 4.0), 64.0, 960.0);

        uint b0, b1, b2, b3, b4;
        packPgroup10(icb, iy0, icr, iy1, b0, b1, b2, b3, b4);
        bytes[i * 5u + 0u] = b0;
        bytes[i * 5u + 1u] = b1;
        bytes[i * 5u + 2u] = b2;
        bytes[i * 5u + 3u] = b3;
        bytes[i * 5u + 4u] = b4;
    }

    uint baseOff = y * gLineBytes + grpX * 20u;
    [unroll]
    for (uint w = 0; w < 5; ++w) {
        uint val = bytes[w * 4u + 0u]
                 | (bytes[w * 4u + 1u] << 8)
                 | (bytes[w * 4u + 2u] << 16)
                 | (bytes[w * 4u + 3u] << 24);
        gOutput.Store(baseOff + w * 4u, val);
    }
}

// Blackmagic IP10 v1.1 (10:8) helpers — exact reference math
int ip10NextTable(int sample) {
    if (sample < 64) return 0;
    if (sample >= 960) return 128;
    return (sample - 64 + 3) / 7;
}

int ip10Decode(int table, uint cw) {
    int idx = (int)(cw & 0x7Fu);
    if ((cw & 0x80u) != 0u) {
        if (idx < table) return idx * 7 + 3;
        return idx * 7 + 131; // 3 + 128
    }
    return table * 7 + idx;
}

uint ip10Encode(int table, int sample, out int decoded) {
    sample = clamp(sample, 0, 1023);
    int losslessLow = table * 7;
    int losslessHigh = losslessLow + 128;
    uint cw;
    if (sample >= losslessLow && sample < losslessHigh) {
        cw = (uint)(sample - losslessLow);
    } else if (sample < losslessLow) {
        cw = 0x80u | (uint)(sample / 7);
    } else {
        cw = 0x80u | (uint)((sample - losslessHigh) / 7 + table);
    }
    decoded = ip10Decode(table, cw);
    return cw;
}

// Blackmagic IP10 10:8 (ST 2110-22): 1 thread = 1 full scanline (row-synchronized)
// Resets Cb, Y0, Cr, Y1 context tables to 64 (prev sample = 0x200) at start of every row.
// Output wire layout matches 8-bit ST 2110-20 UYVY: [Cb, Y0, Cr, Y1] (4 bytes/pgroup).
[numthreads(1, 16, 1)]
void CSIP10(uint3 dtid : SV_DispatchThreadID) {
    uint y = dtid.y;
    if (y >= gOutH) return;

    float invW = 1.0 / (float)gOutW;
    float v = ((float)y + 0.5) / (float)gOutH;
    uint pgCount = gOutW >> 1;

    int tblCb = 64;
    int tblY0 = 64;
    int tblCr = 64;
    int tblY1 = 64;

    uint rowBase = y * gLineBytes;
    for (uint pgX = 0u; pgX < pgCount; ++pgX) {
        float3 c0 = readRgb(float2(((float)(pgX * 2u) + 0.5) * invW, v));
        float3 c1 = readRgb(float2(((float)(pgX * 2u + 1u) + 0.5) * invW, v));

        float y0, cb0, cr0, y1, cb1, cr1;
        rgbToYCbCr(c0, y0, cb0, cr0);
        rgbToYCbCr(c1, y1, cb1, cr1);

        int iy0 = (int)clamp(round(y0 * 4.0), 64.0, 940.0);
        int iy1 = (int)clamp(round(y1 * 4.0), 64.0, 940.0);
        int icb = (int)clamp(round(0.5 * (cb0 + cb1) * 4.0), 64.0, 960.0);
        int icr = (int)clamp(round(0.5 * (cr0 + cr1) * 4.0), 64.0, 960.0);

        int decCb, decY0, decCr, decY1;
        uint cwCb = ip10Encode(tblCb, icb, decCb);
        uint cwY0 = ip10Encode(tblY0, iy0, decY0);
        uint cwCr = ip10Encode(tblCr, icr, decCr);
        uint cwY1 = ip10Encode(tblY1, iy1, decY1);

        tblCb = ip10NextTable(decCb);
        tblY0 = ip10NextTable(decY0);
        tblCr = ip10NextTable(decCr);
        tblY1 = ip10NextTable(decY1);

        uint word = cwCb | (cwY0 << 8) | (cwCr << 16) | (cwY1 << 24);
        gOutput.Store(rowBase + pgX * 4u, word);
    }
}
)";

        const char* entry = ip10_ ? "CSIP10" : ((bit_depth_ == 10) ? "CS10" : "CS8");
        Microsoft::WRL::ComPtr<ID3DBlob> blob, err_blob;
        HRESULT hr = D3DCompile(hlsl, std::strlen(hlsl), "win2110_yuv.hlsl",
                                nullptr, nullptr, entry, "cs_5_0",
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err_blob);
        if (FAILED(hr)) {
            err_out = "D3DCompile failed";
            if (err_blob) {
                err_out += ": ";
                err_out.append(static_cast<const char*>(err_blob->GetBufferPointer()),
                               err_blob->GetBufferSize());
            }
            return false;
        }

        if (FAILED(device_->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs_))) {
            err_out = "CreateComputeShader failed";
            return false;
        }

        ready_ = true;
        return true;
    }

    bool convert(ID3D11Texture2D* src_tex, DXGI_FORMAT src_fmt, uint8_t* dst_packed, bool& wrote_frame) {
        wrote_frame = false;
        if (!ready_ || !src_tex || !dst_packed) return false;

        // Create SRV for this frame's DXGI texture
        D3D11_SHADER_RESOURCE_VIEW_DESC svd {};
        svd.Format = src_fmt;
        svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        svd.Texture2D.MipLevels = 1;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(device_->CreateShaderResourceView(src_tex, &svd, &srv))) {
            return false;
        }

        // Update constants
        uint32_t flags = (bt601_ ? 1u : 0u) | (src_fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2u : 0u);
        D3D11_MAPPED_SUBRESOURCE cmap {};
        if (SUCCEEDED(context_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cmap))) {
            uint32_t* p = reinterpret_cast<uint32_t*>(cmap.pData);
            p[0] = out_w_;
            p[1] = out_h_;
            p[2] = line_bytes_;
            p[3] = flags;
            context_->Unmap(cb_.Get(), 0);
        }

        // Dispatch compute shader
        ID3D11ShaderResourceView* srvs[] = { srv.Get() };
        ID3D11UnorderedAccessView* uavs[] = { uav_.Get() };
        ID3D11SamplerState* samps[] = { sampler_.Get() };
        ID3D11Buffer* cbs[] = { cb_.Get() };

        context_->CSSetShader(cs_.Get(), nullptr, 0);
        context_->CSSetShaderResources(0, 1, srvs);
        context_->CSSetSamplers(0, 1, samps);
        context_->CSSetConstantBuffers(0, 1, cbs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

        UINT gx = ip10_
            ? 1u
            : ((bit_depth_ == 10)
                ? ((out_w_ / 8u) + 7u) / 8u
                : ((out_w_ / 2u) + 15u) / 16u);
        UINT gy = (out_h_ + 15u) / 16u;
        context_->Dispatch(gx, gy, 1);

        // Unbind SRV/UAV so DXGI texture can be released cleanly
        ID3D11ShaderResourceView* null_srv[] = { nullptr };
        ID3D11UnorderedAccessView* null_uav[] = { nullptr };
        context_->CSSetShaderResources(0, 1, null_srv);
        context_->CSSetUnorderedAccessViews(0, 1, null_uav, nullptr);

        // Queue async GPU -> staging copy for current frame
        const int cur = stage_idx_;
        const int prev = cur ^ 1;
        context_->CopyResource(staging_[cur].Get(), gpu_out_.Get());

        // Read back the PREVIOUS staging buffer (already complete -> zero GPU stall!).
        // On the very first frame, read 'cur' synchronously so output starts immediately.
        int read_idx = has_pending_stage_ ? prev : cur;
        UINT map_flags = has_pending_stage_ ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0;
        D3D11_MAPPED_SUBRESOURCE map {};
        HRESULT mhr = context_->Map(staging_[read_idx].Get(), 0, D3D11_MAP_READ, map_flags, &map);
        if (mhr == DXGI_ERROR_WAS_STILL_DRAWING) {
            return true; // Skip swap so caller keeps previous clean buffer
        }
        if (FAILED(mhr)) {
            return false;
        }
        std::memcpy(dst_packed, map.pData, total_bytes_);
        context_->Unmap(staging_[read_idx].Get(), 0);
        has_pending_stage_ = true;
        stage_idx_ = prev;
        wrote_frame = true;
        return true;
    }

    bool is_ready() const { return ready_; }

    void release() {
        ready_ = false;
        has_pending_stage_ = false;
        stage_idx_ = 0;
        cs_.Reset();
        staging_[0].Reset();
        staging_[1].Reset();
        uav_.Reset();
        gpu_out_.Reset();
        cb_.Reset();
        sampler_.Reset();
        device_ = nullptr;
        context_ = nullptr;
    }

private:
    bool ready_ = false;
    uint32_t out_w_ = 0;
    uint32_t out_h_ = 0;
    uint32_t bit_depth_ = 10;
    bool ip10_ = false;
    bool bt601_ = false;
    uint32_t line_bytes_ = 0;
    size_t total_bytes_ = 0;

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> gpu_out_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> staging_[2];
    int stage_idx_ = 0;
    bool has_pending_stage_ = false;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_;
};

} // namespace win2110
