// SPDX-License-Identifier: MIT
// Lightweight DX11 Dual-Kawase frosted-glass backbuffer blur pass.
#pragma once

#ifdef _WIN32

#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "imgui.h"

class HudBlurDX11 {
public:
    ~HudBlurDX11() { Shutdown(); }

    bool Init(ID3D11Device* device) {
        if (ready_) return true;
        if (!device || failed_) return false;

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
            Shutdown();
            failed_ = true;
            return false;
        }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        device->CreateSamplerState(&sd, &sampler_);

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        device->CreateRasterizerState(&rd, &rast_);

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        dsd.StencilEnable = FALSE;
        device->CreateDepthStencilState(&dsd, &depth_);

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        device->CreateBlendState(&bd, &blend_);

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 16;
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&cbd, nullptr, &cbuf_);

        ready_ = (vs_ && downPs_ && upPs_ && sampler_ && rast_ && depth_ && blend_ && cbuf_);
        if (!ready_) {
            Shutdown();
            failed_ = true;
        }
        return ready_;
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
        ready_ = false;
        failed_ = false;
    }

    ImTextureID CaptureAndBlur(ID3D11Device* device, ID3D11DeviceContext* ctx,
                               IDXGISwapChain* swapchain) {
        if (!device || !ctx || !swapchain) return 0;
        if (!Init(device)) return 0;

        ID3D11Texture2D* back = nullptr;
        if (FAILED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                          reinterpret_cast<void**>(&back))) ||
            !back) {
            return 0;
        }

        D3D11_TEXTURE2D_DESC desc{};
        back->GetDesc(&desc);
        if (desc.Width < 64 || desc.Height < 64) {
            back->Release();
            return 0;
        }

        if (!EnsureTargets(device, desc.Width, desc.Height, desc.Format, desc.SampleDesc.Count)) {
            back->Release();
            return 0;
        }

        if (desc.SampleDesc.Count > 1) {
            ctx->ResolveSubresource(copyTex_, 0, back, 0, desc.Format);
        } else {
            ctx->CopyResource(copyTex_, back);
        }
        back->Release();

        // Save full D3D11 state touched by the blur passes
        ID3D11RenderTargetView* oldRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* oldDsv = nullptr;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRtvs, &oldDsv);

        D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        UINT oldVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&oldVpCount, oldVps);

        D3D11_RECT oldScissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        UINT oldScCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetScissorRects(&oldScCount, oldScissors);

        ID3D11InputLayout* oldLayout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ctx->IAGetInputLayout(&oldLayout);
        ctx->IAGetPrimitiveTopology(&oldTopo);

        ID3D11VertexShader* oldVs = nullptr;
        ID3D11PixelShader* oldPs = nullptr;
        ctx->VSGetShader(&oldVs, nullptr, nullptr);
        ctx->PSGetShader(&oldPs, nullptr, nullptr);

        ID3D11BlendState* oldBlend = nullptr;
        FLOAT oldBlendFactor[4]{};
        UINT oldSampleMask = 0xFFFFFFFFu;
        ctx->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

        ID3D11DepthStencilState* oldDepth = nullptr;
        UINT oldStencilRef = 0;
        ctx->OMGetDepthStencilState(&oldDepth, &oldStencilRef);

        ID3D11RasterizerState* oldRast = nullptr;
        ctx->RSGetState(&oldRast);

        ID3D11ShaderResourceView* oldPsSrv = nullptr;
        ID3D11SamplerState* oldPsSamp = nullptr;
        ID3D11Buffer* oldPsCb = nullptr;
        ctx->PSGetShaderResources(0, 1, &oldPsSrv);
        ctx->PSGetSamplers(0, 1, &oldPsSamp);
        ctx->PSGetConstantBuffers(0, 1, &oldPsCb);

        const float isHdr = (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 1.0f : 0.0f;
        const UINT blurW = std::max(16u, width_ / 4);
        const UINT blurH = std::max(16u, height_ / 4);

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(blurW);
        vp.Height = static_cast<float>(blurH);
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetScissorRects(0, nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_, nullptr, 0);
        ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(depth_, 0);
        ctx->RSSetState(rast_);
        ctx->PSSetSamplers(0, 1, &sampler_);
        ctx->PSSetConstantBuffers(0, 1, &cbuf_);

        auto updateCb = [&](float tw, float th, float off, float hdr) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(cbuf_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                float vals[4] = {1.0f / tw, 1.0f / th, off, hdr};
                std::memcpy(mapped.pData, vals, sizeof(vals));
                ctx->Unmap(cbuf_, 0);
            }
        };

        ID3D11ShaderResourceView* nullSrv = nullptr;

        // Pass 1: Backbuffer -> texA (downsample 4x)
        updateCb(static_cast<float>(width_), static_cast<float>(height_), 2.2f, isHdr);
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ctx->OMSetRenderTargets(1, &rtvA_, nullptr);
        ctx->PSSetShader(downPs_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &copySrv_);
        ctx->Draw(3, 0);

        // Pass 2: texA -> texB (upsample blur)
        updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.6f, 0.0f);
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ctx->OMSetRenderTargets(1, &rtvB_, nullptr);
        ctx->PSSetShader(upPs_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srvA_);
        ctx->Draw(3, 0);

        // Pass 3: texB -> texA (downsample 2nd)
        updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.8f, 0.0f);
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ctx->OMSetRenderTargets(1, &rtvA_, nullptr);
        ctx->PSSetShader(downPs_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srvB_);
        ctx->Draw(3, 0);

        // Pass 4: texA -> texB (final upsample)
        updateCb(static_cast<float>(blurW), static_cast<float>(blurH), 1.4f, 0.0f);
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ctx->OMSetRenderTargets(1, &rtvB_, nullptr);
        ctx->PSSetShader(upPs_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srvA_);
        ctx->Draw(3, 0);

        // Unbind blur SRV before ImGui samples srvB_
        ctx->PSSetShaderResources(0, 1, &nullSrv);

        // Restore D3D11 state cleanly
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRtvs, oldDsv);
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            if (oldRtvs[i]) oldRtvs[i]->Release();
        }
        if (oldDsv) oldDsv->Release();

        if (oldVpCount > 0) ctx->RSSetViewports(oldVpCount, oldVps);
        if (oldScCount > 0) ctx->RSSetScissorRects(oldScCount, oldScissors);
        ctx->IASetInputLayout(oldLayout);
        if (oldLayout) oldLayout->Release();
        ctx->IASetPrimitiveTopology(oldTopo);

        ctx->VSSetShader(oldVs, nullptr, 0);
        if (oldVs) oldVs->Release();
        ctx->PSSetShader(oldPs, nullptr, 0);
        if (oldPs) oldPs->Release();

        ctx->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
        if (oldBlend) oldBlend->Release();
        ctx->OMSetDepthStencilState(oldDepth, oldStencilRef);
        if (oldDepth) oldDepth->Release();
        ctx->RSSetState(oldRast);
        if (oldRast) oldRast->Release();

        ctx->PSSetShaderResources(0, 1, &oldPsSrv);
        if (oldPsSrv) oldPsSrv->Release();
        ctx->PSSetSamplers(0, 1, &oldPsSamp);
        if (oldPsSamp) oldPsSamp->Release();
        ctx->PSSetConstantBuffers(0, 1, &oldPsCb);
        if (oldPsCb) oldPsCb->Release();

        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(srvB_));
    }

private:
    bool EnsureTargets(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT fmt, UINT sampleCount) {
        if (copySrv_ && srvB_ && width_ == w && height_ == h && copyFormat_ == fmt &&
            copySampleCount_ == sampleCount) {
            return true;
        }
        ReleaseTargets();

        D3D11_TEXTURE2D_DESC cdesc{};
        cdesc.Width = w;
        cdesc.Height = h;
        cdesc.MipLevels = 1;
        cdesc.ArraySize = 1;
        cdesc.Format = fmt;
        cdesc.SampleDesc.Count = 1;
        cdesc.Usage = D3D11_USAGE_DEFAULT;
        cdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&cdesc, nullptr, &copyTex_)) || !copyTex_) {
            ReleaseTargets();
            return false;
        }

        DXGI_FORMAT srvFmt = fmt;
        if (fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) srvFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        else if (fmt == DXGI_FORMAT_B8G8R8A8_TYPELESS) srvFmt = DXGI_FORMAT_B8G8R8A8_UNORM;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = srvFmt;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(copyTex_, &srvDesc, &copySrv_)) || !copySrv_) {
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

        if (FAILED(device->CreateTexture2D(&bdesc, nullptr, &texA_)) || !texA_ ||
            FAILED(device->CreateRenderTargetView(texA_, nullptr, &rtvA_)) || !rtvA_ ||
            FAILED(device->CreateShaderResourceView(texA_, nullptr, &srvA_)) || !srvA_ ||
            FAILED(device->CreateTexture2D(&bdesc, nullptr, &texB_)) || !texB_ ||
            FAILED(device->CreateRenderTargetView(texB_, nullptr, &rtvB_)) || !rtvB_ ||
            FAILED(device->CreateShaderResourceView(texB_, nullptr, &srvB_)) || !srvB_) {
            ReleaseTargets();
            return false;
        }

        width_ = w;
        height_ = h;
        copyFormat_ = fmt;
        copySampleCount_ = sampleCount;
        return true;
    }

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
