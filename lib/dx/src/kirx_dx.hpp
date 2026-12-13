#pragma once
#ifndef _WIN32
#error "dx.d3d12 requires Windows"
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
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
