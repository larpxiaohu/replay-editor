// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "overlay.h"
#include "pipelines.h"

namespace replay::overlay {
// Render the UI into a transparent scRGB layer. Blend that premultiplied layer
// over a copy of the original scanout pixel in linear Rec.709, then encode once.
class Composite {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D12RootSignature> root;
    Ptr<ID3D12PipelineState> pipeline;
    Ptr<ID3D12Resource> scene, layer;
public:
    UINT64 width{};
    UINT height{};
    // Everything the driver may take long for: compiles both programs. Any thread.
    static HRESULT make_pipeline(ID3D12Device* d, DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE color,
                                 ID3D12RootSignature** rootOut, ID3D12PipelineState** pipelineOut) {
        const bool srgb = fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0};
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.DescriptorTable = {1,&range};
        D3D12_ROOT_SIGNATURE_DESC sig{1,&param,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
        Ptr<ID3DBlob> bytes, vs, ps;
        HRESULT hr = D3D12SerializeRootSignature(&sig,D3D_ROOT_SIGNATURE_VERSION_1,&bytes,nullptr);
        if (FAILED(hr)) return hr;
        hr = d->CreateRootSignature(0,bytes->GetBufferPointer(),bytes->GetBufferSize(),IID_PPV_ARGS(rootOut));
        if (FAILED(hr)) return hr;
        static constexpr char shader[] =
#include "../color/transfer.inc"
        R"(
        Texture2D<float4> scene : register(t0);
        Texture2D<float4> layer : register(t1);
        float4 vs(uint id:SV_VertexID):SV_Position {
            return float4(id == 2 ? 3 : -1,id == 1 ? 3 : -1,0,1);
        }
        float4 ps(float4 position:SV_Position):SV_Target {
            int3 pixel = int3(position.xy,0);
            float4 ui = layer.Load(pixel);
            if (ui.a == 0) discard;
            float4 dst = scene.Load(pixel);
            float3 light = ui.rgb + (1-ui.a)*decodeColor(dst.rgb,SPACE);
            float3 rgb = SRGB_VIEW ? saturate(light*(80./203.)) : encodeColor(light,SPACE);
            return float4(rgb,ui.a+(1-ui.a)*dst.a);
        })";
        D3D_SHADER_MACRO macros[]={{"SPACE",color == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? "12":"0"},
                                   {"SRGB_VIEW",srgb ? "1":"0"},{}};
        hr = D3DCompile(shader,sizeof(shader)-1,nullptr,macros,nullptr,"vs","vs_5_0",0,0,&vs,nullptr);
        if (FAILED(hr)) return hr;
        hr = D3DCompile(shader,sizeof(shader)-1,nullptr,macros,nullptr,"ps","ps_5_0",0,0,&ps,nullptr);
        if (FAILED(hr)) return hr;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
        p.pRootSignature=*rootOut;
        p.VS={vs->GetBufferPointer(),vs->GetBufferSize()};
        p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
        p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
        p.RasterizerState.DepthClipEnable=TRUE;
        p.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
        p.SampleMask=UINT_MAX;
        p.SampleDesc.Count=p.NumRenderTargets=1;
        p.RTVFormats[0]=fmt;
        p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        return d->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(pipelineOut));
    }

    HRESULT initialize(ID3D12Device* d, D3D12_RESOURCE_DESC desc, DXGI_FORMAT fmt, const Kit& kit,
                       D3D12_CPU_DESCRIPTOR_HANDLE srv, UINT step) {
        root = kit.blendRoot;
        pipeline = kit.blendPipeline;
        if (!root || !pipeline) return E_FAIL;
        width = desc.Width;
        height = desc.Height;
        DXGI_FORMAT sceneFormat = fmt;
        const bool srgb = fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if (srgb) sceneFormat = fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Format = sceneFormat;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        HRESULT hr = d->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&scene));
        if (FAILED(hr)) return hr;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hr = d->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_RENDER_TARGET,nullptr,IID_PPV_ARGS(&layer));
        if (FAILED(hr)) return hr;
        d->CreateShaderResourceView(scene.Get(),nullptr,srv);
        srv.ptr += step;
        d->CreateShaderResourceView(layer.Get(),nullptr,srv);
        return S_OK;
    }

    static void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                           D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition={resource,0,before,after};
        list->ResourceBarrier(1,&barrier);
    }

    void begin(const Frame& f,D3D12_CPU_DESCRIPTOR_HANDLE rtv) {
        transition(f.commands,f.buffer,f.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        f.commands->CopyResource(scene.Get(),f.buffer);
        transition(f.commands,scene.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        f.device->CreateRenderTargetView(layer.Get(),nullptr,rtv);
        constexpr float clear[4]{};
        f.commands->ClearRenderTargetView(rtv,clear,0,nullptr);
    }

    void finish(const Frame& f,D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_GPU_DESCRIPTOR_HANDLE srv) {
        auto list=f.commands;
        transition(list,layer.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition(list,f.buffer,D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format=f.format;
        view.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2D;
        f.device->CreateRenderTargetView(f.buffer,&view,rtv);
        list->OMSetRenderTargets(1,&rtv,FALSE,nullptr);
        list->SetGraphicsRootSignature(root.Get());
        list->SetPipelineState(pipeline.Get());
        list->SetGraphicsRootDescriptorTable(0,srv);
        D3D12_VIEWPORT viewport{0,0,float(width),float(height),0,1};
        D3D12_RECT rect{0,0,LONG(width),LONG(height)};
        list->RSSetViewports(1,&viewport);
        list->RSSetScissorRects(1,&rect);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3,1,0,0);
        transition(list,f.buffer,D3D12_RESOURCE_STATE_RENDER_TARGET,f.state);
        transition(list,scene.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
        transition(list,layer.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
};
}
