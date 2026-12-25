#pragma once
#ifndef _WIN32
#error "dx.d3d12 requires Windows"
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdint>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>

namespace kirx_dx {
template <class T>
struct Object {
    T* ptr = nullptr;
};

using Factory = Object<IDXGIFactory4>;
using Adapter = Object<IDXGIAdapter1>;
using Device = Object<ID3D12Device>;
using Queue = Object<ID3D12CommandQueue>;
using SwapChain = Object<IDXGISwapChain1>;
using SwapChain3 = Object<IDXGISwapChain3>;
using Allocator = Object<ID3D12CommandAllocator>;
using Commands = Object<ID3D12GraphicsCommandList>;
using Fence = Object<ID3D12Fence>;
using Heap = Object<ID3D12DescriptorHeap>;
using Resource = Object<ID3D12Resource>;
using Root = Object<ID3D12RootSignature>;
using Pipeline = Object<ID3D12PipelineState>;
using Blob = Object<ID3DBlob>;
using Guid = GUID;
using QueueDesc = D3D12_COMMAND_QUEUE_DESC;
using SwapDesc = DXGI_SWAP_CHAIN_DESC1;
using HeapDesc = D3D12_DESCRIPTOR_HEAP_DESC;
using CpuHandle = D3D12_CPU_DESCRIPTOR_HANDLE;
using Viewport = D3D12_VIEWPORT;
using Rect = D3D12_RECT;

struct Window {
    HWND handle = nullptr;
};

struct Event {
    HANDLE handle = nullptr;
};

template <class T>
inline ULONG AddRef(Object<T> object) {
    return object.ptr->AddRef();
}

template <class T>
inline ULONG Release(Object<T>& object) {
    auto* ptr = object.ptr;
    object.ptr = nullptr;
    return ptr ? ptr->Release() : 0;
}

inline Guid SwapChain3IID() {
    return __uuidof(IDXGISwapChain3);
}

inline HRESULT QueryInterface(SwapChain chain, Guid iid, SwapChain3& out) {
    if (!IsEqualGUID(iid, __uuidof(IDXGISwapChain3))) {
        return E_NOINTERFACE;
    }
    return chain.ptr->QueryInterface(iid, reinterpret_cast<void**>(&out.ptr));
}

template <class Fn>
inline Fn resolve(const wchar_t* dll, const char* name) {
    auto module = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? reinterpret_cast<Fn>(GetProcAddress(module, name)) : nullptr;
}

inline HRESULT CreateFactory(UINT flags, Factory& out) {
    static auto fn = resolve<decltype(&CreateDXGIFactory2)>(L"dxgi.dll", "CreateDXGIFactory2");
    return fn ? fn(flags, IID_PPV_ARGS(&out.ptr)) : E_NOTIMPL;
}

inline HRESULT EnumWarpAdapter(Factory factory, Adapter& out) {
    return factory.ptr->EnumWarpAdapter(IID_PPV_ARGS(&out.ptr));
}

inline HRESULT EnumAdapters1(Factory factory, UINT index, Adapter& out) {
    return factory.ptr->EnumAdapters1(index, &out.ptr);
}

inline HRESULT CreateDevice(Adapter adapter, UINT level, Device& out) {
    static auto fn = resolve<decltype(&D3D12CreateDevice)>(L"d3d12.dll", "D3D12CreateDevice");
    return fn ? fn(adapter.ptr, static_cast<D3D_FEATURE_LEVEL>(level), IID_PPV_ARGS(&out.ptr))
              : E_NOTIMPL;
}

inline HRESULT CreateCommandQueue(Device device, QueueDesc desc, Queue& out) {
    return device.ptr->CreateCommandQueue(&desc, IID_PPV_ARGS(&out.ptr));
}

inline HRESULT CreateSwapChainForHwnd(Factory factory, Queue queue, Window window, SwapDesc desc,
                                      SwapChain& out) {
    return factory.ptr->CreateSwapChainForHwnd(queue.ptr, window.handle, &desc, nullptr, nullptr,
                                               &out.ptr);
}

inline UINT GetCurrentBackBufferIndex(SwapChain3 chain) {
    return chain.ptr->GetCurrentBackBufferIndex();
}

inline HRESULT GetBuffer(SwapChain3 chain, UINT index, Resource& out) {
    return chain.ptr->GetBuffer(index, IID_PPV_ARGS(&out.ptr));
}

inline HRESULT Present(SwapChain3 chain, UINT sync, UINT flags) {
    return chain.ptr->Present(sync, flags);
}

inline HRESULT CreateDescriptorHeap(Device d, HeapDesc desc, Heap& out) {
    return d.ptr->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&out.ptr));
}

inline CpuHandle GetCPUDescriptorHandleForHeapStart(Heap heap) {
    return heap.ptr->GetCPUDescriptorHandleForHeapStart();
}

inline void CreateRenderTargetView(Device d, Resource r, CpuHandle handle) {
    d.ptr->CreateRenderTargetView(r.ptr, nullptr, handle);
}

inline HRESULT CreateCommandAllocator(Device d, UINT type, Allocator& out) {
    return d.ptr->CreateCommandAllocator(static_cast<D3D12_COMMAND_LIST_TYPE>(type),
                                         IID_PPV_ARGS(&out.ptr));
}

inline HRESULT CreateCommandList(Device d, UINT type, Allocator a, Pipeline p, Commands& out) {
    return d.ptr->CreateCommandList(0, static_cast<D3D12_COMMAND_LIST_TYPE>(type), a.ptr, p.ptr,
                                    IID_PPV_ARGS(&out.ptr));
}

inline HRESULT Close(Commands c) {
    return c.ptr->Close();
}

inline void ExecuteCommandLists(Queue q, Commands c) {
    ID3D12CommandList* lists[]{c.ptr};
    q.ptr->ExecuteCommandLists(1, lists);
}

inline void Transition(Commands c, Resource r, UINT before, UINT after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r.ptr, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                    static_cast<D3D12_RESOURCE_STATES>(before),
                    static_cast<D3D12_RESOURCE_STATES>(after)};
    c.ptr->ResourceBarrier(1, &b);
}

inline HRESULT CreateFence(Device d, UINT64 initial, Fence& out) {
    return d.ptr->CreateFence(initial, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&out.ptr));
}

inline HRESULT Signal(Queue q, Fence f, UINT64 value) {
    return q.ptr->Signal(f.ptr, value);
}

inline HRESULT SetEventOnCompletion(Fence f, UINT64 value, Event event) {
    return f.ptr->SetEventOnCompletion(value, event.handle);
}

inline Event NewEvent() {
    return {CreateEventW(nullptr, FALSE, FALSE, nullptr)};
}

inline UINT Wait(Event event) {
    return WaitForSingleObject(event.handle, INFINITE);
}

inline void DestroyEvent(Event event) {
    CloseHandle(event.handle);
}
} // namespace kirx_dx

namespace kirx_dx {
inline HRESULT SerializeEmptyRootSignature(UINT flags, Blob& out) {
    static auto fn = resolve<decltype(&D3D12SerializeRootSignature)>(L"d3d12.dll",
                                                                     "D3D12SerializeRootSignature");
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.Flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(flags);
    return fn ? fn(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &out.ptr, nullptr) : E_NOTIMPL;
}

inline HRESULT CreateRootSignature(Device d, Blob blob, Root& out) {
    return d.ptr->CreateRootSignature(0, blob.ptr->GetBufferPointer(), blob.ptr->GetBufferSize(),
                                      IID_PPV_ARGS(&out.ptr));
}

inline HRESULT Compile(const char* source, const char* entry, const char* target, Blob& out) {
    static auto fn = resolve<decltype(&D3DCompile)>(L"d3dcompiler_47.dll", "D3DCompile");
    return fn ? fn(source, static_cast<SIZE_T>(lstrlenA(source)), nullptr, nullptr, nullptr, entry,
                   target, 0, 0, &out.ptr, nullptr)
              : E_NOTIMPL;
}

inline HRESULT ShaderBlob(const std::uint8_t* data, int size, Blob& out) {
    if (!data || size <= 0 || out.ptr) return E_INVALIDARG;
    static auto fn = resolve<decltype(&D3DCreateBlob)>(L"d3dcompiler_47.dll", "D3DCreateBlob");
    if (!fn) return E_NOTIMPL;
    auto hr = fn(static_cast<SIZE_T>(size), &out.ptr);
    if (SUCCEEDED(hr)) memcpy(out.ptr->GetBufferPointer(), data, static_cast<SIZE_T>(size));
    return hr;
}

inline HRESULT WriteWords(Resource r, const std::uint32_t* words, int count) {
    if (!r.ptr || !words || count <= 0) return E_INVALIDARG;
    auto desc = r.ptr->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || static_cast<UINT64>(count) > desc.Width / 4)
        return E_INVALIDARG;
    D3D12_RANGE empty{}, written{0, static_cast<SIZE_T>(count) * 4};
    void* dest = nullptr;
    auto hr = r.ptr->Map(0, &empty, &dest);
    if (FAILED(hr)) return hr;
    memcpy(dest, words, written.End);
    r.ptr->Unmap(0, &written);
    return S_OK;
}

using PipelineDesc = D3D12_GRAPHICS_PIPELINE_STATE_DESC;

inline PipelineDesc DefaultPipeline(Root root, Blob vs, Blob ps, UINT format) {
    PipelineDesc desc{};
    desc.pRootSignature = root.ptr;
    desc.VS = {vs.ptr->GetBufferPointer(), vs.ptr->GetBufferSize()};
    desc.PS = {ps.ptr->GetBufferPointer(), ps.ptr->GetBufferSize()};
    desc.BlendState.RenderTarget[0] = {FALSE,
                                       FALSE,
                                       D3D12_BLEND_ONE,
                                       D3D12_BLEND_ZERO,
                                       D3D12_BLEND_OP_ADD,
                                       D3D12_BLEND_ONE,
                                       D3D12_BLEND_ZERO,
                                       D3D12_BLEND_OP_ADD,
                                       D3D12_LOGIC_OP_NOOP,
                                       D3D12_COLOR_WRITE_ENABLE_ALL};
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = static_cast<DXGI_FORMAT>(format);
    desc.SampleDesc.Count = 1;
    return desc;
}

inline HRESULT CreateGraphicsPipelineState(Device d, PipelineDesc desc, Pipeline& out) {
    return d.ptr->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out.ptr));
}

inline void SetGraphicsRootSignature(Commands c, Root r) {
    c.ptr->SetGraphicsRootSignature(r.ptr);
}

inline void RSSetViewports(Commands c, Viewport v) {
    c.ptr->RSSetViewports(1, &v);
}

inline void RSSetScissorRects(Commands c, Rect rect) {
    c.ptr->RSSetScissorRects(1, &rect);
}

inline void OMSetRenderTargets(Commands c, CpuHandle h) {
    c.ptr->OMSetRenderTargets(1, &h, FALSE, nullptr);
}

inline void ClearRenderTargetView(Commands c, CpuHandle h, float r, float g, float b, float a) {
    const float color[]{r, g, b, a};
    c.ptr->ClearRenderTargetView(h, color, 0, nullptr);
}

inline void IASetPrimitiveTopology(Commands c, UINT type) {
    c.ptr->IASetPrimitiveTopology(static_cast<D3D12_PRIMITIVE_TOPOLOGY>(type));
}

inline void DrawInstanced(Commands c, UINT vertices, UINT instances, UINT start, UINT first) {
    c.ptr->DrawInstanced(vertices, instances, start, first);
}

using SampleDesc = DXGI_SAMPLE_DESC;
} // namespace kirx_dx

namespace kirx_dx {
inline HRESULT CreateBuffer(Device d, UINT heap, UINT64 bytes, UINT state, UINT flags,
                            Resource& output) {
    D3D12_HEAP_PROPERTIES h{};
    h.Type = static_cast<D3D12_HEAP_TYPE>(heap);
    D3D12_RESOURCE_DESC b{};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = bytes;
    b.Height = b.DepthOrArraySize = b.MipLevels = b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    b.Flags = static_cast<D3D12_RESOURCE_FLAGS>(flags);
    return d.ptr->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &b,
                                          static_cast<D3D12_RESOURCE_STATES>(state), nullptr,
                                          IID_PPV_ARGS(&output.ptr));
}

inline HRESULT CreateTexture2D(Device d, UINT width, UINT height, UINT format, UINT state,
                               UINT flags, Resource& output) {
    D3D12_HEAP_PROPERTIES h{};
    h.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC b{};
    b.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    b.Width = width;
    b.Height = height;
    b.DepthOrArraySize = b.MipLevels = 1;
    b.SampleDesc.Count = 1;
    b.Format = static_cast<DXGI_FORMAT>(format);
    b.Flags = static_cast<D3D12_RESOURCE_FLAGS>(flags);
    return d.ptr->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &b,
                                          static_cast<D3D12_RESOURCE_STATES>(state), nullptr,
                                          IID_PPV_ARGS(&output.ptr));
}

inline HRESULT MapWord(Resource r, UINT offset, UINT& value, bool write) {
    auto desc = r.ptr->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || UINT64(offset) + 4 > desc.Width) {
        return E_INVALIDARG;
    }
    D3D12_RANGE empty{}, range{offset, SIZE_T(offset) + 4};
    void* p = nullptr;
    HRESULT hr = r.ptr->Map(0, write ? &empty : &range, &p);
    if (FAILED(hr)) {
        return hr;
    }
    auto* data = static_cast<BYTE*>(p) + offset;
    if (write) {
        memcpy(data, &value, 4);
    } else {
        memcpy(&value, data, 4);
    }
    r.ptr->Unmap(0, write ? &range : &empty);
    return S_OK;
}

inline HRESULT WriteU32(Resource r, UINT offset, UINT value) {
    return MapWord(r, offset, value, true);
}

inline HRESULT WriteF32(Resource r, UINT offset, float value) {
    UINT bits;
    memcpy(&bits, &value, 4);
    return WriteU32(r, offset, bits);
}

inline HRESULT ReadU32(Resource r, UINT offset, UINT& value) {
    return MapWord(r, offset, value, false);
}

inline void CopyBufferRegion(Commands c, Resource dst, UINT64 target, Resource src, UINT64 start,
                             UINT64 bytes) {
    c.ptr->CopyBufferRegion(dst.ptr, target, src.ptr, start, bytes);
}

inline HRESULT CopyTextureRegion(Commands c, Resource texture, Resource buffer, bool upload) {
    auto desc = texture.ptr->GetDesc();
    Device d;
    auto hr = texture.ptr->GetDevice(IID_PPV_ARGS(&d.ptr));
    if (FAILED(hr)) {
        return hr;
    }
    D3D12_TEXTURE_COPY_LOCATION t{}, b{};
    t.pResource = texture.ptr;
    b.pResource = buffer.ptr;
    b.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    UINT64 bytes = 0;
    d.ptr->GetCopyableFootprints(&desc, 0, 1, 0, &b.PlacedFootprint, nullptr, nullptr, &bytes);
    Release(d);
    if (buffer.ptr->GetDesc().Width < bytes) {
        return E_INVALIDARG;
    }
    c.ptr->CopyTextureRegion(upload ? &t : &b, 0, 0, 0, upload ? &b : &t, nullptr);
    return S_OK;
}

inline void IASetVertexBuffers(Commands c, Resource r, UINT slot, UINT stride, UINT bytes) {
    D3D12_VERTEX_BUFFER_VIEW v{r.ptr->GetGPUVirtualAddress(), bytes, stride};
    c.ptr->IASetVertexBuffers(slot, 1, &v);
}

inline void IASetIndexBuffer(Commands c, Resource r, UINT format, UINT bytes) {
    D3D12_INDEX_BUFFER_VIEW v{r.ptr->GetGPUVirtualAddress(), bytes,
                              static_cast<DXGI_FORMAT>(format)};
    c.ptr->IASetIndexBuffer(&v);
}

inline void DrawIndexedInstanced(Commands c, UINT count, UINT instances, UINT first, INT base,
                                 UINT instance) {
    c.ptr->DrawIndexedInstanced(count, instances, first, base, instance);
}

inline UINT64 GetCompletedValue(Fence f) {
    return f.ptr->GetCompletedValue();
}

inline HRESULT SerializeMeshRootSignature(UINT srvRegister, UINT cbRegister, UINT uavRegister,
                                          Blob& output) {
    static auto fn = resolve<decltype(&D3D12SerializeRootSignature)>(L"d3d12.dll",
                                                                     "D3D12SerializeRootSignature");
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, srvRegister, 0, 0};
    D3D12_ROOT_PARAMETER p[3]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[0].DescriptorTable = {1, &range};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    p[1].Descriptor.ShaderRegister = cbRegister;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[2].Descriptor.ShaderRegister = uavRegister;
    D3D12_ROOT_SIGNATURE_DESC desc{3, p, 0, nullptr,
                                   D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    return fn ? fn(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &output.ptr, nullptr) : E_NOTIMPL;
}

inline void SetPanelInput(PipelineDesc& state) {
    static const D3D12_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
    state.InputLayout = {elements, 4};
    auto& blend = state.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
}
inline void SetPositionInput(PipelineDesc& state, UINT format) {
    static const D3D12_INPUT_ELEMENT_DESC positions[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
         0}};
    state.InputLayout = {positions, 1};
    state.DSVFormat = static_cast<DXGI_FORMAT>(format);
    state.DepthStencilState.DepthEnable = TRUE;
    state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
}

inline void CreateDepthStencilView(Device d, Resource r, CpuHandle h) {
    d.ptr->CreateDepthStencilView(r.ptr, nullptr, h);
}

inline void CreateShaderResourceView(Device d, Resource r, CpuHandle h) {
    d.ptr->CreateShaderResourceView(r.ptr, nullptr, h);
}

inline void ClearDepthStencilView(Commands c, CpuHandle h, float depth) {
    c.ptr->ClearDepthStencilView(h, D3D12_CLEAR_FLAG_DEPTH, depth, 0, 0, nullptr);
}

inline void OMSetRenderTargetsDepth(Commands c, CpuHandle color, CpuHandle depth) {
    c.ptr->OMSetRenderTargets(1, &color, FALSE, &depth);
}

inline void SetDescriptorHeaps(Commands c, Heap h) {
    c.ptr->SetDescriptorHeaps(1, &h.ptr);
}

inline void SetGraphicsRootDescriptorTable(Commands c, UINT slot, Heap h) {
    c.ptr->SetGraphicsRootDescriptorTable(slot, h.ptr->GetGPUDescriptorHandleForHeapStart());
}

inline void SetGraphicsRootConstantBufferView(Commands c, UINT slot, Resource r) {
    c.ptr->SetGraphicsRootConstantBufferView(slot, r.ptr->GetGPUVirtualAddress());
}

inline HRESULT CreateComputePipelineState(Device d, Root root, Blob cs, Pipeline& output) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.ptr;
    desc.CS = {cs.ptr->GetBufferPointer(), cs.ptr->GetBufferSize()};
    return d.ptr->CreateComputePipelineState(&desc, IID_PPV_ARGS(&output.ptr));
}

inline void SetPipelineState(Commands c, Pipeline p) {
    c.ptr->SetPipelineState(p.ptr);
}

inline void SetComputeRootSignature(Commands c, Root r) {
    c.ptr->SetComputeRootSignature(r.ptr);
}

inline void SetComputeRootUnorderedAccessView(Commands c, UINT slot, Resource r) {
    c.ptr->SetComputeRootUnorderedAccessView(slot, r.ptr->GetGPUVirtualAddress());
}

inline void Dispatch(Commands c, UINT x, UINT y, UINT z) {
    c.ptr->Dispatch(x, y, z);
}
} // namespace kirx_dx
