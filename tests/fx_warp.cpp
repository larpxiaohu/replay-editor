// SPDX-License-Identifier: GPL-3.0-only
// Standalone WARP test. Build command in docs/FX.md.
#include "../src/fx/pipeline.h"
#include "../src/fx/cube.h"
#include <dxgi1_4.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
using namespace replay::fx;
static void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
static void require(bool ok) { if (!ok) throw E_FAIL; }

int main() {
    try {
        std::istringstream valid("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
        std::istringstream invalid("LUT_3D_SIZE 2\n1 1 1\n");
        Cube cube;
        require(readCube(valid,cube) && cube.texels.size()==8 && cube.texels[1][0]==1);
        require(!readCube(invalid,cube) && cube.texels.size()==8);
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        ComPtr<ID3D12Device> device;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        check(D3D12CreateDevice(warp.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)));
        Pipeline pipeline;
        ComPtr<ID3DBlob> errors;
        HRESULT hr = pipeline.initialize(device.Get(),&errors);
        if (errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()),stderr);
        check(hr);
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12CommandQueue> queue;
        D3D12_COMMAND_QUEUE_DESC q{};
        check(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
        check(device->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocator)));
        check(device->CreateCommandList(0,q.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)));
        ComPtr<ID3D12DescriptorHeap> heap;
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,10,
                                      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,0};
        check(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)));
        auto cpu = [&](UINT i) {
            auto h = heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += i*device->GetDescriptorHandleIncrementSize(hd.Type);
            return h;
        };
        auto resource = [&](D3D12_RESOURCE_DESC desc,D3D12_HEAP_TYPE type,D3D12_RESOURCE_STATES state) {
            D3D12_HEAP_PROPERTIES props{};
            props.Type=type; props.CreationNodeMask=props.VisibleNodeMask=1;
            ComPtr<ID3D12Resource> res;
            check(device->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,IID_PPV_ARGS(&res)));
            return res;
        };
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; tex.Width=3; tex.Height=1;
        tex.DepthOrArraySize=tex.MipLevels=1; tex.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        tex.SampleDesc.Count=1; tex.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        auto source=resource(tex,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
        auto history=resource(tex,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto output=resource(tex,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width=1024; buffer.Height=1;
        buffer.DepthOrArraySize=buffer.MipLevels=1; buffer.SampleDesc.Count=1;
        buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        auto upload=resource(buffer,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
        auto download=resource(buffer,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST);
        float* ptr;
        check(upload->Map(0,nullptr,reinterpret_cast<void**>(&ptr)));
        for(int i=0;i<12;++i) ptr[i]=float(i);
        ptr[128]=0.25f; ptr[129]=0.5f; ptr[130]=0.75f; ptr[131]=1.0f;
        upload->Unmap(0,nullptr);
        D3D12_TEXTURE_COPY_LOCATION linear{};
        linear.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint.Footprint={tex.Format,3,1,1,256};
        linear.pResource=upload.Get();
        D3D12_TEXTURE_COPY_LOCATION image{};
        image.pResource=source.Get();
        list->CopyTextureRegion(&image,0,0,0,&linear,nullptr);
        auto transition=[&](ID3D12Resource* r,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){
            D3D12_RESOURCE_BARRIER b{}; b.Transition={r,0,before,after}; list->ResourceBarrier(1,&b);
        };
        transition(source.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto volumeDesc = tex;
        volumeDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        volumeDesc.Width = 1;
        auto lut = resource(volumeDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
        image.pResource = lut.Get();
        linear.PlacedFootprint.Offset = 512;
        linear.PlacedFootprint.Footprint.Width = 1;
        list->CopyTextureRegion(&image,0,0,0,&linear,nullptr);
        transition(lut.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        linear.PlacedFootprint.Offset = 0;
        linear.PlacedFootprint.Footprint.Width = 3;
        for(UINT base : {0u,5u}) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format=tex.Format; srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D; srv.Texture2D.MipLevels=1;
            device->CreateShaderResourceView(source.Get(),&srv,cpu(base));
            device->CreateShaderResourceView(source.Get(),&srv,cpu(base+1));
            device->CreateShaderResourceView(base ? history.Get() : source.Get(),&srv,cpu(base+2));
            srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE3D; srv.Texture3D.MipLevels=1;
            device->CreateShaderResourceView(lut.Get(),&srv,cpu(base+3));
            device->CreateUnorderedAccessView(base ? output.Get() : history.Get(),nullptr,nullptr,cpu(base+4));
        }
        ComPtr<ID3D12Fence> fence;
        check(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
        UINT64 serial = 0;
        auto run = [&](const Settings& settings, UINT sample, DXGI_COLOR_SPACE_TYPE convertSpace=DXGI_COLOR_SPACE_CUSTOM, bool roundTrip=false) {
            if (serial) {
                check(allocator->Reset());
                check(list->Reset(allocator.Get(),nullptr));
                transition(history.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                transition(output.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            device->CreateShaderResourceView(convertSpace == DXGI_COLOR_SPACE_CUSTOM ? source.Get() : history.Get(),nullptr,cpu(5));
            if (convertSpace != DXGI_COLOR_SPACE_CUSTOM)
                check(pipeline.convert(list.Get(),heap.Get(),0,3,1,convertSpace,true));
            else check(pipeline.record(list.Get(),heap.Get(),0,3,1,0.125,settings));
            transition(history.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (roundTrip) check(pipeline.convert(list.Get(),heap.Get(),5,3,1,convertSpace,false));
            else check(pipeline.accumulate(list.Get(),heap.Get(),5,3,1,sample));
            transition(output.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);
            image.pResource=output.Get(); linear.pResource=download.Get();
            list->CopyTextureRegion(&linear,0,0,0,&image,nullptr);
            check(list->Close());
            ID3D12CommandList* submitted[]={list.Get()};
            queue->ExecuteCommandLists(1,submitted);
            check(queue->Signal(fence.Get(),++serial)); check(fence->SetEventOnCompletion(serial,nullptr));
            check(device->GetDeviceRemovedReason());
            check(download->Map(0,nullptr,reinterpret_cast<void**>(&ptr)));
            std::array<float,12> pixels;
            std::copy_n(ptr,pixels.size(),pixels.begin());
            download->Unmap(0,nullptr);
            return pixels;
        };
        auto identity = run({},1);
        for(int i=0;i<12;++i) require(std::abs(identity[i]-float(i))<0.0001f);
        // Source pixel two is linear scRGB (4,5,6); encoding exercises the
        // primary transform as well as PQ. SDR clips all three channels.
        auto pq=run({},1,DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        require(std::abs(pq[4]-.642f)<.005f && std::abs(pq[5]-.652f)<.005f &&
                std::abs(pq[6]-.670f)<.005f && pq[7]==7);
        auto recovered=run({},1,DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,true);
        for (int i=0;i<12;++i) require(std::abs(recovered[i]-identity[i])<.003f);
        auto sdr=run({},1,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        require(std::abs(sdr[4]-1)<.0001f && std::abs(sdr[1]-.661f)<.005f);
        require(run({},1,DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)==identity);
        Settings fx;
        fx.lutMix=1;
        auto graded=run(fx,2);
        for(int i=0;i<12;++i) {
            float expected=float(i);
            if (i%4 != 3) expected=(expected+0.25f*(1+i%4))*0.5f;
            require(std::abs(graded[i]-expected)<0.0001f);
        }
        fx={}; fx.shutter=1;
        require(run(fx,2)[4]<3.5f);
        fx={}; fx.aperturePixels=10; fx.focusDistance=4;
        auto focused=run(fx,2);
        require(std::abs(focused[4]-4)<0.0001f && focused[8]<7.9f);
        fx={}; fx.shakePixels=3;
        auto shaken=run(fx,2);
        require(shaken!=identity && shaken==run(fx,2));
        std::puts("FX WARP dispatch, readback and LUT parser passed.");
    } catch (HRESULT hr) {
        std::fprintf(stderr,"FX test failed: 0x%08lx\n",hr);
        return 1;
    }
}
