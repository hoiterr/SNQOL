// SPDX-License-Identifier: MIT
// Lightweight DX11 Dual-Kawase frosted-glass backbuffer blur pass.
#pragma once

#ifdef _WIN32

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "imgui.h"

class HudBlurDX11 {
public:
    struct FormatPlan {
        DXGI_FORMAT texFormat = DXGI_FORMAT_UNKNOWN;      // copyTex_ resource format
        DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;      // copySrv_ concrete view format
        DXGI_FORMAT resolveFormat = DXGI_FORMAT_UNKNOWN;  // typed format for ResolveSubresource
        bool isHdr = false;
        bool supported = false;
    };

    static FormatPlan ResolveFormatPlan(DXGI_FORMAT backFmt) noexcept {
        switch (backFmt) {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
                return {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                        DXGI_FORMAT_R8G8B8A8_UNORM, false, true};
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                return {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM,
                        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false, true};
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                return {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM,
                        DXGI_FORMAT_R8G8B8A8_UNORM, false, true};

            case DXGI_FORMAT_B8G8R8A8_UNORM:
                return {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_FORMAT_B8G8R8A8_UNORM, false, true};
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                return {DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, false, true};
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                return {DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_FORMAT_B8G8R8A8_UNORM, false, true};

            case DXGI_FORMAT_B8G8R8X8_UNORM:
                return {DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM,
                        DXGI_FORMAT_B8G8R8X8_UNORM, false, true};
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                return {DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
                        DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, false, true};
            case DXGI_FORMAT_B8G8R8X8_TYPELESS:
                return {DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
                        DXGI_FORMAT_B8G8R8X8_UNORM, false, true};

            case DXGI_FORMAT_R10G10B10A2_UNORM:
                return {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
                        DXGI_FORMAT_R10G10B10A2_UNORM, false, true};
            case DXGI_FORMAT_R10G10B10A2_TYPELESS:
                return {DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM,
                        DXGI_FORMAT_R10G10B10A2_UNORM, false, true};

            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                return {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
                        DXGI_FORMAT_R16G16B16A16_FLOAT, true, true};
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
                return {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
                        DXGI_FORMAT_R16G16B16A16_FLOAT, true, true};

            default:
                return {};
        }
    }

    static bool IsDeviceLostHr(HRESULT hr) noexcept {
        return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
               hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
    }

    ~HudBlurDX11() { Shutdown(); }

    bool Init(ID3D11Device* device) {
        if (!device) return false;
        if (device_ != nullptr && device_ != device) {
            Shutdown();
        }
        if (FAILED(device->GetDeviceRemovedReason())) {
            Shutdown();
            return false;
        }
        if (ready_) return true;
        if (failed_) return false;

        static constexpr const char kVsSrc[] = R"(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}
)";

        static constexpr const char kDownPsSrc[] = R"(
Texture2D srcTex : register(t0);
SamplerState linSamp : register(s0);
cbuffer BlurParams : register(b0) {
    float2 texelSize;
    float offset;
    float isHdr;
};
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
    float2 d = texelSize * offset;
    float3 c = srcTex.Sample(linSamp, uv).rgb * 4.0;
    c += srcTex.Sample(linSamp, uv - d).rgb;
    c += srcTex.Sample(linSamp, uv + d).rgb;
    c += srcTex.Sample(linSamp, uv + float2(d.x, -d.y)).rgb;
    c += srcTex.Sample(linSamp, uv + float2(-d.x, d.y)).rgb;
    c *= (1.0 / 8.0);
    if (isHdr > 0.5) {
        c = max(c, 0.0);
        c = pow(saturate(c / (1.0 + c * 0.25)), 1.0 / 2.2);
    }
    return float4(saturate(c), 1.0);
}
)";

        static constexpr const char kUpPsSrc[] = R"(
Texture2D srcTex : register(t0);
SamplerState linSamp : register(s0);
cbuffer BlurParams : register(b0) {
    float2 texelSize;
    float offset;
    float isHdr;
};
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
    float2 d = texelSize * offset;
    float3 c = 0;
    c += srcTex.Sample(linSamp, uv + float2(-d.x * 2.0, 0.0)).rgb;
    c += srcTex.Sample(linSamp, uv + float2(-d.x, d.y)).rgb * 2.0;
    c += srcTex.Sample(linSamp, uv + float2(0.0, d.y * 2.0)).rgb;
    c += srcTex.Sample(linSamp, uv + float2(d.x, d.y)).rgb * 2.0;
    c += srcTex.Sample(linSamp, uv + float2(d.x * 2.0, 0.0)).rgb;
    c += srcTex.Sample(linSamp, uv + float2(d.x, -d.y)).rgb * 2.0;
    c += srcTex.Sample(linSamp, uv + float2(0.0, -d.y * 2.0)).rgb;
    c += srcTex.Sample(linSamp, uv + float2(-d.x, -d.y)).rgb * 2.0;
    return float4(saturate(c * (1.0 / 12.0)), 1.0);
}
)";

        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* downBlob = nullptr;
        ID3DBlob* upBlob = nullptr;
        auto compile = [](const char* src, size_t len, const char* target, ID3DBlob** out) -> bool {
            return SUCCEEDED(D3DCompile(src, len, nullptr, nullptr, nullptr, "main", target, 0, 0,
                                        out, nullptr)) &&
                   *out != nullptr;
        };

        if (!compile(kVsSrc, sizeof(kVsSrc) - 1, "vs_4_0", &vsBlob) ||
            !compile(kDownPsSrc, sizeof(kDownPsSrc) - 1, "ps_4_0", &downBlob) ||
            !compile(kUpPsSrc, sizeof(kUpPsSrc) - 1, "ps_4_0", &upBlob)) {
            if (vsBlob) vsBlob->Release();
            if (downBlob) downBlob->Release();
            if (upBlob) upBlob->Release();
            failed_ = true;
            return false;
        }

        const HRESULT hrVs = device->CreateVertexShader(vsBlob->GetBufferPointer(),
                                                        vsBlob->GetBufferSize(), nullptr, &vs_);
        const HRESULT hrDown = device->CreatePixelShader(downBlob->GetBufferPointer(),
                                                         downBlob->GetBufferSize(), nullptr,
                                                         &downPs_);
        const HRESULT hrUp = device->CreatePixelShader(upBlob->GetBufferPointer(),
                                                       upBlob->GetBufferSize(), nullptr, &upPs_);
        vsBlob->Release();
        downBlob->Release();
        upBlob->Release();

        if (FAILED(hrVs) || FAILED(hrDown) || FAILED(hrUp)) {
            const bool devLost = IsDeviceLostHr(hrVs) || IsDeviceLostHr(hrDown) ||
                                 IsDeviceLostHr(hrUp) || FAILED(device->GetDeviceRemovedReason());
            Shutdown();
            failed_ = !devLost;
            return false;
        }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        const HRESULT hrSamp = device->CreateSamplerState(&sd, &sampler_);

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        const HRESULT hrRast = device->CreateRasterizerState(&rd, &rast_);

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        dsd.StencilEnable = FALSE;
        const HRESULT hrDepth = device->CreateDepthStencilState(&dsd, &depth_);

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        const HRESULT hrBlend = device->CreateBlendState(&bd, &blend_);

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 16;
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        const HRESULT hrCb = device->CreateBuffer(&cbd, nullptr, &cbuf_);

        const bool allOk = SUCCEEDED(hrSamp) && SUCCEEDED(hrRast) && SUCCEEDED(hrDepth) &&
                           SUCCEEDED(hrBlend) && SUCCEEDED(hrCb) && vs_ && downPs_ && upPs_ &&
                           sampler_ && rast_ && depth_ && blend_ && cbuf_;
        if (!allOk) {
            const bool devLost = IsDeviceLostHr(hrSamp) || IsDeviceLostHr(hrRast) ||
                                 IsDeviceLostHr(hrDepth) || IsDeviceLostHr(hrBlend) ||
                                 IsDeviceLostHr(hrCb) || FAILED(device->GetDeviceRemovedReason());
            Shutdown();
            failed_ = !devLost;
            return false;
        }

        device_ = device;
        ready_ = true;
        return true;
    }

    void ReleaseTargets() {
        auto rel = [](auto*& p) {
            if (p) {
                p->Release();
                p = nullptr;
            }
        };
        rel(copySrv_);
        rel(copyTex_);
        rel(srvA_);
        rel(rtvA_);
        rel(texA_);
        rel(srvB_);
        rel(rtvB_);
        rel(texB_);
        width_ = 0;
        height_ = 0;
        copyFormat_ = DXGI_FORMAT_UNKNOWN;
        copySampleCount_ = 0;
    }

    void Shutdown() {
        ReleaseTargets();
        auto rel = [](auto*& p) {
            if (p) {
                p->Release();
                p = nullptr;
            }
        };
        rel(cbuf_);
        rel(blend_);
        rel(depth_);
        rel(rast_);
        rel(sampler_);
        rel(upPs_);
        rel(downPs_);
        rel(vs_);
        device_ = nullptr;
        ready_ = false;
        failed_ = false;
    }

    ImTextureID CaptureAndBlur(ID3D11Device* device, ID3D11DeviceContext* ctx,
                               IDXGISwapChain* swapchain) {
        if (!device || !ctx || !swapchain) return 0;
        if (FAILED(device->GetDeviceRemovedReason())) {
            Shutdown();
            return 0;
        }
        if (!Init(device)) return 0;

        ID3D11Texture2D* back = nullptr;
        const HRESULT hrBuf = swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                                   reinterpret_cast<void**>(&back));
        if (FAILED(hrBuf) || !back) {
            if (IsDeviceLostHr(hrBuf) || FAILED(device->GetDeviceRemovedReason())) {
                Shutdown();
            }
            return 0;
        }

        ScopedComPtr<ID3D11Texture2D> backGuard(back);

        D3D11_TEXTURE2D_DESC desc{};
        back->GetDesc(&desc);
        if (desc.Width < 64 || desc.Height < 64) {
            return 0;
        }

        const FormatPlan plan = ResolveFormatPlan(desc.Format);
        if (!plan.supported) {
            return 0;
        }

        bool targetDeviceLost = false;
        if (!EnsureTargets(device, desc.Width, desc.Height, desc.Format, plan,
                           desc.SampleDesc.Count, targetDeviceLost)) {
            if (targetDeviceLost || FAILED(device->GetDeviceRemovedReason())) {
                Shutdown();
            }
            return 0;
        }

        if (desc.SampleDesc.Count > 1) {
            ctx->ResolveSubresource(copyTex_, 0, back, 0, plan.resolveFormat);
        } else {
            ctx->CopySubresourceRegion(copyTex_, 0, 0, 0, 0, back, 0, nullptr);
        }
        backGuard.Reset();

        const float isHdr = plan.isHdr ? 1.0f : 0.0f;
        const UINT blurW = std::max(16u, width_ / 4);
        const UINT blurH = std::max(16u, height_ / 4);

        bool passesOk = false;
        bool mapDeviceLost = false;

        {
            // RAII guard guarantees full D3D11 pipeline state restoration and balanced COM
            // ref-counts on every normal exit, early return, or exception.
            PipelineStateGuard stateGuard(ctx);

            D3D11_VIEWPORT vp{};
            vp.Width = static_cast<float>(blurW);
            vp.Height = static_cast<float>(blurH);
            vp.MaxDepth = 1.0f;
            ctx->RSSetViewports(1, &vp);
            ctx->RSSetScissorRects(0, nullptr);

            ID3D11Buffer* nullVb = nullptr;
            UINT zeroStride = 0;
            UINT zeroOffset = 0;
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->IASetVertexBuffers(0, 1, &nullVb, &zeroStride, &zeroOffset);
            ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);

            ctx->VSSetShader(vs_, nullptr, 0);
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->HSSetShader(nullptr, nullptr, 0);
            ctx->DSSetShader(nullptr, nullptr, 0);
            ctx->CSSetShader(nullptr, nullptr, 0);

            ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(depth_, 0);
            ctx->RSSetState(rast_);
            ctx->PSSetSamplers(0, 1, &sampler_);
            ctx->PSSetConstantBuffers(0, 1, &cbuf_);

            auto updateCb = [&](float tw, float th, float off, float hdr) -> bool {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                const HRESULT hrMap = ctx->Map(cbuf_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
                if (FAILED(hrMap) || !mapped.pData) {
                    if (IsDeviceLostHr(hrMap)) mapDeviceLost = true;
                    return false;
                }
                const float vals[4] = {1.0f / tw, 1.0f / th, off, hdr};
                std::memcpy(mapped.pData, vals, sizeof(vals));
                ctx->Unmap(cbuf_, 0);
                return true;
            };

            ID3D11ShaderResourceView* nullSrv = nullptr;

            // Pass 1: Backbuffer -> texA (downsample 4x)
            if (updateCb(static_cast<float>(width_), static_cast<float>(height_), 2.2f, isHdr)) {
                ctx->PSSetShaderResources(0, 1, &nullSrv);
                ctx->OMSetRenderTargets(1, &rtvA_, nullptr);
                ctx->PSSetShader(downPs_, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &copySrv_);
                ctx->Draw(3, 0);

                // Pass 2: texA -> texB (upsample blur)
                if (updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.6f, 0.0f)) {
                    ctx->PSSetShaderResources(0, 1, &nullSrv);
                    ctx->OMSetRenderTargets(1, &rtvB_, nullptr);
                    ctx->PSSetShader(upPs_, nullptr, 0);
                    ctx->PSSetShaderResources(0, 1, &srvA_);
                    ctx->Draw(3, 0);

                    // Pass 3: texB -> texA (downsample 2nd)
                    if (updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.8f,
                                 0.0f)) {
                        ctx->PSSetShaderResources(0, 1, &nullSrv);
                        ctx->OMSetRenderTargets(1, &rtvA_, nullptr);
                        ctx->PSSetShader(downPs_, nullptr, 0);
                        ctx->PSSetShaderResources(0, 1, &srvB_);
                        ctx->Draw(3, 0);

                        // Pass 4: texA -> texB (final upsample)
                        if (updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.4f,
                                     0.0f)) {
                            ctx->PSSetShaderResources(0, 1, &nullSrv);
                            ctx->OMSetRenderTargets(1, &rtvB_, nullptr);
                            ctx->PSSetShader(upPs_, nullptr, 0);
                            ctx->PSSetShaderResources(0, 1, &srvA_);
                            ctx->Draw(3, 0);
                            passesOk = true;
                        }
                    }
                }
            }
        }

        if (mapDeviceLost || FAILED(device->GetDeviceRemovedReason())) {
            Shutdown();
            return 0;
        }
        if (!passesOk || !srvB_) {
            return 0;
        }

        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(srvB_));
    }

private:
    template <typename T>
    struct ScopedComPtr {
        T* ptr = nullptr;
        explicit ScopedComPtr(T* p = nullptr) noexcept : ptr(p) {}
        ~ScopedComPtr() { Reset(); }
        ScopedComPtr(const ScopedComPtr&) = delete;
        ScopedComPtr& operator=(const ScopedComPtr&) = delete;
        void Reset() noexcept {
            if (ptr) {
                ptr->Release();
                ptr = nullptr;
            }
        }
    };

    struct PipelineStateGuard {
        static constexpr UINT kMaxClassInstances = D3D11_SHADER_MAX_INTERFACES;

        ID3D11DeviceContext* ctx = nullptr;

        ID3D11RenderTargetView* oldRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* oldDsv = nullptr;

        D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        UINT oldVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

        D3D11_RECT oldScissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        UINT oldScCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

        ID3D11InputLayout* oldLayout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ID3D11Buffer* oldVb0 = nullptr;
        UINT oldVbStride = 0;
        UINT oldVbOffset = 0;
        ID3D11Buffer* oldIb = nullptr;
        DXGI_FORMAT oldIbFmt = DXGI_FORMAT_UNKNOWN;
        UINT oldIbOffset = 0;

        ID3D11VertexShader* oldVs = nullptr;
        ID3D11ClassInstance* oldVsInst[kMaxClassInstances]{};
        UINT oldVsInstCount = kMaxClassInstances;

        ID3D11PixelShader* oldPs = nullptr;
        ID3D11ClassInstance* oldPsInst[kMaxClassInstances]{};
        UINT oldPsInstCount = kMaxClassInstances;

        ID3D11GeometryShader* oldGs = nullptr;
        ID3D11ClassInstance* oldGsInst[kMaxClassInstances]{};
        UINT oldGsInstCount = kMaxClassInstances;

        ID3D11HullShader* oldHs = nullptr;
        ID3D11ClassInstance* oldHsInst[kMaxClassInstances]{};
        UINT oldHsInstCount = kMaxClassInstances;

        ID3D11DomainShader* oldDs = nullptr;
        ID3D11ClassInstance* oldDsInst[kMaxClassInstances]{};
        UINT oldDsInstCount = kMaxClassInstances;

        ID3D11ComputeShader* oldCs = nullptr;
        ID3D11ClassInstance* oldCsInst[kMaxClassInstances]{};
        UINT oldCsInstCount = kMaxClassInstances;

        ID3D11BlendState* oldBlend = nullptr;
        FLOAT oldBlendFactor[4]{};
        UINT oldSampleMask = 0xFFFFFFFFu;

        ID3D11DepthStencilState* oldDepth = nullptr;
        UINT oldStencilRef = 0;

        ID3D11RasterizerState* oldRast = nullptr;

        ID3D11ShaderResourceView* oldPsSrv = nullptr;
        ID3D11SamplerState* oldPsSamp = nullptr;
        ID3D11Buffer* oldPsCb = nullptr;

        explicit PipelineStateGuard(ID3D11DeviceContext* context) : ctx(context) {
            if (!ctx) return;
            ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRtvs, &oldDsv);
            ctx->RSGetViewports(&oldVpCount, oldVps);
            ctx->RSGetScissorRects(&oldScCount, oldScissors);
            ctx->RSGetState(&oldRast);

            ctx->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);
            ctx->OMGetDepthStencilState(&oldDepth, &oldStencilRef);

            ctx->IAGetInputLayout(&oldLayout);
            ctx->IAGetPrimitiveTopology(&oldTopo);
            ctx->IAGetVertexBuffers(0, 1, &oldVb0, &oldVbStride, &oldVbOffset);
            ctx->IAGetIndexBuffer(&oldIb, &oldIbFmt, &oldIbOffset);

            ctx->VSGetShader(&oldVs, oldVsInst, &oldVsInstCount);
            ctx->PSGetShader(&oldPs, oldPsInst, &oldPsInstCount);
            ctx->GSGetShader(&oldGs, oldGsInst, &oldGsInstCount);
            ctx->HSGetShader(&oldHs, oldHsInst, &oldHsInstCount);
            ctx->DSGetShader(&oldDs, oldDsInst, &oldDsInstCount);
            ctx->CSGetShader(&oldCs, oldCsInst, &oldCsInstCount);

            oldVsInstCount = std::min(oldVsInstCount, kMaxClassInstances);
            oldPsInstCount = std::min(oldPsInstCount, kMaxClassInstances);
            oldGsInstCount = std::min(oldGsInstCount, kMaxClassInstances);
            oldHsInstCount = std::min(oldHsInstCount, kMaxClassInstances);
            oldDsInstCount = std::min(oldDsInstCount, kMaxClassInstances);
            oldCsInstCount = std::min(oldCsInstCount, kMaxClassInstances);

            ctx->PSGetShaderResources(0, 1, &oldPsSrv);
            ctx->PSGetSamplers(0, 1, &oldPsSamp);
            ctx->PSGetConstantBuffers(0, 1, &oldPsCb);
        }

        ~PipelineStateGuard() {
            if (!ctx) return;

            auto releaseInstances = [](ID3D11ClassInstance** arr, UINT count) {
                for (UINT i = 0; i < count; ++i) {
                    if (arr[i]) {
                        arr[i]->Release();
                        arr[i] = nullptr;
                    }
                }
            };

            // Unbind blur SRV & RTV first so restoring game targets never triggers D3D11 hazards.
            ID3D11ShaderResourceView* nullSrv = nullptr;
            ctx->PSSetShaderResources(0, 1, &nullSrv);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);

            ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRtvs, oldDsv);
            for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                if (oldRtvs[i]) oldRtvs[i]->Release();
            }
            if (oldDsv) oldDsv->Release();

            ctx->RSSetViewports(oldVpCount, oldVpCount > 0 ? oldVps : nullptr);
            ctx->RSSetScissorRects(oldScCount, oldScCount > 0 ? oldScissors : nullptr);
            ctx->RSSetState(oldRast);
            if (oldRast) oldRast->Release();

            ctx->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
            if (oldBlend) oldBlend->Release();
            ctx->OMSetDepthStencilState(oldDepth, oldStencilRef);
            if (oldDepth) oldDepth->Release();

            ctx->IASetInputLayout(oldLayout);
            if (oldLayout) oldLayout->Release();
            ctx->IASetPrimitiveTopology(oldTopo);
            ctx->IASetVertexBuffers(0, 1, &oldVb0, &oldVbStride, &oldVbOffset);
            if (oldVb0) oldVb0->Release();
            ctx->IASetIndexBuffer(oldIb, oldIbFmt, oldIbOffset);
            if (oldIb) oldIb->Release();

            ctx->VSSetShader(oldVs, oldVsInst, oldVsInstCount);
            if (oldVs) oldVs->Release();
            releaseInstances(oldVsInst, oldVsInstCount);

            ctx->PSSetShader(oldPs, oldPsInst, oldPsInstCount);
            if (oldPs) oldPs->Release();
            releaseInstances(oldPsInst, oldPsInstCount);

            ctx->GSSetShader(oldGs, oldGsInst, oldGsInstCount);
            if (oldGs) oldGs->Release();
            releaseInstances(oldGsInst, oldGsInstCount);

            ctx->HSSetShader(oldHs, oldHsInst, oldHsInstCount);
            if (oldHs) oldHs->Release();
            releaseInstances(oldHsInst, oldHsInstCount);

            ctx->DSSetShader(oldDs, oldDsInst, oldDsInstCount);
            if (oldDs) oldDs->Release();
            releaseInstances(oldDsInst, oldDsInstCount);

            ctx->CSSetShader(oldCs, oldCsInst, oldCsInstCount);
            if (oldCs) oldCs->Release();
            releaseInstances(oldCsInst, oldCsInstCount);

            ctx->PSSetShaderResources(0, 1, &oldPsSrv);
            if (oldPsSrv) oldPsSrv->Release();
            ctx->PSSetSamplers(0, 1, &oldPsSamp);
            if (oldPsSamp) oldPsSamp->Release();
            ctx->PSSetConstantBuffers(0, 1, &oldPsCb);
            if (oldPsCb) oldPsCb->Release();
        }

        PipelineStateGuard(const PipelineStateGuard&) = delete;
        PipelineStateGuard& operator=(const PipelineStateGuard&) = delete;
    };

    bool EnsureTargets(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT backFmt,
                       const FormatPlan& plan, UINT sampleCount, bool& outDeviceLost) {
        outDeviceLost = false;
        if (copySrv_ && srvB_ && width_ == w && height_ == h && copyFormat_ == backFmt &&
            copySampleCount_ == sampleCount) {
            return true;
        }
        ReleaseTargets();

        UINT srvSupport = 0;
        const HRESULT hrFmt = device->CheckFormatSupport(plan.srvFormat, &srvSupport);
        if (FAILED(hrFmt) || !(srvSupport & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
            if (IsDeviceLostHr(hrFmt)) outDeviceLost = true;
            return false;
        }
        if (sampleCount > 1) {
            UINT resolveSupport = 0;
            const HRESULT hrRes = device->CheckFormatSupport(plan.resolveFormat, &resolveSupport);
            if (FAILED(hrRes) || !(resolveSupport & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)) {
                if (IsDeviceLostHr(hrRes)) outDeviceLost = true;
                return false;
            }
        }

        auto checkHr = [&](HRESULT hr) -> bool {
            if (FAILED(hr)) {
                if (IsDeviceLostHr(hr)) outDeviceLost = true;
                return false;
            }
            return true;
        };

        D3D11_TEXTURE2D_DESC cdesc{};
        cdesc.Width = w;
        cdesc.Height = h;
        cdesc.MipLevels = 1;
        cdesc.ArraySize = 1;
        cdesc.Format = plan.texFormat;
        cdesc.SampleDesc.Count = 1;
        cdesc.Usage = D3D11_USAGE_DEFAULT;
        cdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (!checkHr(device->CreateTexture2D(&cdesc, nullptr, &copyTex_)) || !copyTex_) {
            ReleaseTargets();
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = plan.srvFormat;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;
        if (!checkHr(device->CreateShaderResourceView(copyTex_, &srvDesc, &copySrv_)) ||
            !copySrv_) {
            ReleaseTargets();
            return false;
        }

        const UINT blurW = std::max(16u, w / 4);
        const UINT blurH = std::max(16u, h / 4);
        D3D11_TEXTURE2D_DESC bdesc{};
        bdesc.Width = blurW;
        bdesc.Height = blurH;
        bdesc.MipLevels = 1;
        bdesc.ArraySize = 1;
        bdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        bdesc.SampleDesc.Count = 1;
        bdesc.Usage = D3D11_USAGE_DEFAULT;
        bdesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        if (!checkHr(device->CreateTexture2D(&bdesc, nullptr, &texA_)) || !texA_ ||
            !checkHr(device->CreateRenderTargetView(texA_, nullptr, &rtvA_)) || !rtvA_ ||
            !checkHr(device->CreateShaderResourceView(texA_, nullptr, &srvA_)) || !srvA_ ||
            !checkHr(device->CreateTexture2D(&bdesc, nullptr, &texB_)) || !texB_ ||
            !checkHr(device->CreateRenderTargetView(texB_, nullptr, &rtvB_)) || !rtvB_ ||
            !checkHr(device->CreateShaderResourceView(texB_, nullptr, &srvB_)) || !srvB_) {
            ReleaseTargets();
            return false;
        }

        width_ = w;
        height_ = h;
        copyFormat_ = backFmt;
        copySampleCount_ = sampleCount;
        return true;
    }

    ID3D11Device* device_ = nullptr;
    bool ready_ = false;
    bool failed_ = false;
    UINT width_ = 0;
    UINT height_ = 0;
    DXGI_FORMAT copyFormat_ = DXGI_FORMAT_UNKNOWN;
    UINT copySampleCount_ = 0;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* downPs_ = nullptr;
    ID3D11PixelShader* upPs_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11RasterizerState* rast_ = nullptr;
    ID3D11DepthStencilState* depth_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11Buffer* cbuf_ = nullptr;

    ID3D11Texture2D* copyTex_ = nullptr;
    ID3D11ShaderResourceView* copySrv_ = nullptr;
    ID3D11Texture2D* texA_ = nullptr;
    ID3D11RenderTargetView* rtvA_ = nullptr;
    ID3D11ShaderResourceView* srvA_ = nullptr;
    ID3D11Texture2D* texB_ = nullptr;
    ID3D11RenderTargetView* rtvB_ = nullptr;
    ID3D11ShaderResourceView* srvB_ = nullptr;
};

#endif  // _WIN32
