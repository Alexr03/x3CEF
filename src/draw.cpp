// The page in the game's frames. The browser writes finished pictures into textures both processes can open
// (shared.hpp). At each present the newest one whose fence has passed is drawn over the back buffer, and the
// cursor over that. The game never waits for the browser.
#include "x3cef.hpp"

#include "frame_hook.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <iterator>

namespace {

constexpr int kFrames = 3; // of ours the GPU may be behind before the present waits for it
const char kShader[] = "Texture2D t : register(t0); SamplerState s : register(s0);"
                       "cbuffer c : register(b0) { float4 at; float4 of; };" // where on the frame, and which part of the texture; both left, top, right, bottom in 0 to 1
                       "struct V { float4 p : SV_Position; float2 uv : TEXCOORD; };"
                       "V vs(uint id : SV_VertexID) { V o; float2 k = float2(id & 1, id >> 1); o.uv = lerp(of.xy, of.zw, k);"
                       " o.p = float4(lerp(at.xy, at.zw, k) * float2(2, -2) + float2(-1, 1), 0, 1); return o; }"
                       // Chromium's colours are sRGB, multiplied by their alpha; each shader returns its own kind, multiplied too.
                       "float4 ps(V i) : SV_Target { return t.Sample(s, i.uv); }"
                       "float3 lin(float4 c) { return pow(saturate(c.rgb / max(c.a, 1e-4)), 2.2); }"
                       "float4 ps_linear(V i) : SV_Target { float4 c = t.Sample(s, i.uv); return float4(lin(c) * 2.5 * c.a, c.a); }" // scRGB: 1 is 80 nits
                       // HDR10: to the Rec. 2020 colours, white at 200 nits, then the PQ curve; blended in PQ, near to how the eye sees it.
                       "float4 ps_hdr(V i) : SV_Target { float4 s0 = t.Sample(s, i.uv); float3 c = lin(s0);"
                       " c = float3(dot(c, float3(0.6274, 0.3293, 0.0433)), dot(c, float3(0.0691, 0.9195, 0.0114)), dot(c, float3(0.0164, 0.0880, 0.8956))) * 0.02;"
                       " float3 p = pow(c, 0.1593017578); c = pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375); return float4(c * s0.a, s0.a); }";

std::atomic<bool> g_failed{false};
std::atomic<int> g_shape{0};

template <class T>
void drop(T*& held)
{
    if (held)
        held->Release();
    held = nullptr;
}

bool fail(const char* what, HRESULT result)
{
    say("drawing stopped: %s gave 0x%08lX", what, static_cast<unsigned long>(result));
    g_failed = true;
    return false;
}
#define TRY(call)                \
    if (FAILED(result = (call))) \
        return fail(#call, result)

// One set of the browser's textures, opened on the game's device.
struct Pictures {
    unsigned generation;
    ID3D12Resource* slot[kSlots];
};

// Everything below is used with the frame hook's lock held.
struct Gpu { // shared by every swap chain of one device
    ID3D12Device* device;
    ID3D12RootSignature* root;
    ID3DBlob *vs, *ps, *ps_linear, *ps_hdr;
    ID3D12DescriptorHeap* views; // a view per slot, then the cursors'
    UINT view_size;
    ID3D12Fence* browser; // the browser's fence
    Pictures pictures;
    int current; // the slot being shown, or -1
    ID3D12Resource *cursors, *cursors_from; // every Shape side by side, and the memory they are copied from
    bool cursors_in;
} g{.current = -1};

constexpr int kCell = 64; // a cursor's room in the texture
POINT g_hot[static_cast<int>(Shape::count)];
int g_cursor_size = 32;

struct PerChain {
    ID3D12Fence* fence;
    HANDLE done;
    UINT64 sent;
    ID3D12CommandAllocator* allocator[kFrames];
    UINT64 frame_sent[kFrames];
    unsigned frame;
    ID3D12GraphicsCommandList* list;
    ID3D12DescriptorHeap* target;
    ID3D12PipelineState* pipeline;
    DXGI_FORMAT format;
    UINT64 slot_used[kSlots]; // the fence's value of the last frame that read each slot
    ID3D12QueryHeap* clock;
    ID3D12Resource* times;
    UINT64 clock_rate;
    // Since the last report:
    unsigned presents, drawn;
    double gpu_ms, cpu_ms;
    unsigned timed;
} g_chains[frame_hook::kChains]{};

LUID g_luid{};
bool g_device_known = false;

void idle(PerChain& c)
{
    if (c.fence && c.fence->GetCompletedValue() < c.sent && SUCCEEDED(c.fence->SetEventOnCompletion(c.sent, c.done)))
        WaitForSingleObject(c.done, 2000);
}

void drop_pictures()
{
    for (PerChain& c : g_chains) {
        idle(c);
        std::fill(std::begin(c.slot_used), std::end(c.slot_used), 0);
    }
    for (ID3D12Resource*& slot : g.pictures.slot)
        drop(slot);
    g.pictures.generation = 0;
    g.current = -1;
    g_shared->held = 0;
}

void drop_device()
{
    drop_pictures();
    drop(g.browser);
    drop(g.cursors);
    drop(g.cursors_from);
    g.cursors_in = false;
    drop(g.views);
    drop(g.vs);
    drop(g.ps);
    drop(g.ps_linear);
    drop(g.ps_hdr);
    drop(g.root);
    drop(g.device);
    g_device_known = false;
}

void forget(int index)
{
    PerChain& c = g_chains[index];
    idle(c);
    for (ID3D12CommandAllocator*& allocator : c.allocator)
        drop(allocator);
    drop(c.list);
    drop(c.target);
    drop(c.pipeline);
    drop(c.clock);
    drop(c.times);
    drop(c.fence);
    if (c.done)
        CloseHandle(c.done);
    c = {};
}

// The player's own cursors, drawn on black and on white to find how see-through each pixel is.
bool make_cursors()
{
    constexpr int kCount = static_cast<int>(Shape::count);
    const wchar_t* const names[kCount] = {IDC_ARROW, IDC_HAND, IDC_IBEAM, IDC_CROSS, IDC_WAIT, IDC_HELP, IDC_SIZEWE, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZENESW, IDC_SIZEALL, IDC_NO};
    HRESULT result;
    D3D12_RESOURCE_DESC shape{};
    shape.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    shape.Width = kCell * kCount;
    shape.Height = kCell;
    shape.DepthOrArraySize = shape.MipLevels = 1;
    shape.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    shape.SampleDesc.Count = 1;
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    TRY(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g.cursors)));
    UINT64 bytes = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
    g.device->GetCopyableFootprints(&shape, 0, 1, 0, &foot, nullptr, nullptr, &bytes);
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    TRY(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g.cursors_from)));
    unsigned char* to = nullptr;
    const D3D12_RANGE none{};
    TRY(g.cursors_from->Map(0, &none, reinterpret_cast<void**>(&to)));

    g_cursor_size = std::clamp(GetSystemMetrics(SM_CXCURSOR), 16, kCell);
    BITMAPINFO info{{sizeof(BITMAPINFOHEADER), kCell * kCount, -kCell, 1, 32, BI_RGB}};
    const HDC dc = CreateCompatibleDC(nullptr);
    unsigned* on[2]{};
    HBITMAP maps[2];
    for (int white = 0; white < 2; ++white) {
        maps[white] = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&on[white]), nullptr, 0);
        const HGDIOBJ before = SelectObject(dc, maps[white]);
        PatBlt(dc, 0, 0, kCell * kCount, kCell, white ? WHITENESS : BLACKNESS);
        for (int i = 0; i < kCount; ++i) {
            const HCURSOR cursor = LoadCursorW(nullptr, names[i]);
            DrawIconEx(dc, i * kCell, 0, cursor, g_cursor_size, g_cursor_size, 0, nullptr, DI_NORMAL);
            ICONINFO about{};
            if (!white && GetIconInfo(cursor, &about)) {
                BITMAP size{};
                GetObjectW(about.hbmMask, sizeof size, &size);
                const int real = size.bmWidth ? size.bmWidth : g_cursor_size;
                g_hot[i] = {MulDiv(about.xHotspot, g_cursor_size, real), MulDiv(about.yHotspot, g_cursor_size, real)};
                DeleteObject(about.hbmMask);
                if (about.hbmColor)
                    DeleteObject(about.hbmColor);
            }
        }
        GdiFlush();
        SelectObject(dc, before);
    }
    for (int y = 0; y < kCell; ++y)
        for (int x = 0; x < kCell * kCount; ++x) {
            const unsigned black = on[0][y * kCell * kCount + x] & 0xFFFFFF, white = on[1][y * kCell * kCount + x] & 0xFFFFFF;
            const int seen = static_cast<int>(white >> 8 & 255) - static_cast<int>(black >> 8 & 255); // how much of the ground shows
            const unsigned pixel = seen < 0 ? 0xFFFFFFFF : static_cast<unsigned>(255 - seen) << 24 | black; // below 0 it inverts the ground: white will do
            std::memcpy(to + foot.Offset + static_cast<std::size_t>(y) * foot.Footprint.RowPitch + x * 4, &pixel, 4);
        }
    for (const HBITMAP map : maps)
        DeleteObject(map);
    DeleteDC(dc);
    g.cursors_from->Unmap(0, nullptr);
    D3D12_CPU_DESCRIPTOR_HANDLE view = g.views->GetCPUDescriptorHandleForHeapStart();
    view.ptr += static_cast<SIZE_T>(kSlots) * g.view_size;
    g.device->CreateShaderResourceView(g.cursors, nullptr, view);
    return true;
}

bool make_device(ID3D12Device* device)
{
    HRESULT result;
    g.device = device;
    device->AddRef();
    TRY(D3DCompile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &g.vs, nullptr));
    TRY(D3DCompile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &g.ps, nullptr));
    TRY(D3DCompile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "ps_linear", "ps_5_0", 0, 0, &g.ps_linear, nullptr));
    TRY(D3DCompile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "ps_hdr", "ps_5_0", 0, 0, &g.ps_hdr, nullptr));
    const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSlots + 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    TRY(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g.views)));
    g.view_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable = {1, &range};
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants = {0, 0, 8};
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_DESC signature{2, parameters, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* blob = nullptr;
    TRY(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
    result = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g.root));
    blob->Release();
    if (FAILED(result))
        return fail("CreateRootSignature", result);
    if (!make_cursors())
        return false;
    g_luid = device->GetAdapterLuid();
    g_device_known = true;
    return true;
}

// A swap chain was made (frame_hook.hpp).
void made(int index, const frame_hook::Chain& chain)
{
    DXGI_SWAP_CHAIN_DESC shape{};
    chain.chain->GetDesc(&shape);
    say("swap chain %d: %ux%u, format %d, %u buffers", index, shape.BufferDesc.Width, shape.BufferDesc.Height, static_cast<int>(shape.BufferDesc.Format), shape.BufferCount);
    ID3D12Device* device = nullptr;
    if (FAILED(chain.queue->GetDevice(IID_PPV_ARGS(&device))))
        return;
    if (device != g.device) {
        for (int i = 0; i < frame_hook::kChains; ++i)
            forget(i); // what was made belongs to the old device; made again at the next present
        drop_device();
        g_failed = false;
        make_device(device);
    }
    device->Release();
}

bool make_chain(PerChain& c, ID3D12CommandQueue* queue)
{
    if (c.fence)
        return true;
    HRESULT result;
    for (ID3D12CommandAllocator*& allocator : c.allocator)
        TRY(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    TRY(g.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, c.allocator[0], nullptr, IID_PPV_ARGS(&c.list)));
    c.list->Close();
    const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    TRY(g.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&c.target)));
    const D3D12_QUERY_HEAP_DESC clock{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kFrames * 2, 0};
    TRY(g.device->CreateQueryHeap(&clock, IID_PPV_ARGS(&c.clock)));
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = kFrames * 2 * sizeof(UINT64);
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_HEAP_PROPERTIES readback{D3D12_HEAP_TYPE_READBACK};
    TRY(g.device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&c.times)));
    TRY(queue->GetTimestampFrequency(&c.clock_rate));
    c.done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    TRY(g.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&c.fence))); // last: it says the rest is there
    return true;
}

bool make_pipeline(PerChain& c, DXGI_FORMAT format)
{
    if (c.pipeline && c.format == format)
        return true;
    idle(c);
    drop(c.pipeline);
    HRESULT result;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g.root;
    d.VS = {g.vs->GetBufferPointer(), g.vs->GetBufferSize()};
    // shortcut: a 10-bit back buffer is taken to be HDR10 (the runner's is); an SDR 10-bit one would show the page too dark.
    ID3DBlob* const ps = format == DXGI_FORMAT_R10G10B10A2_UNORM ? g.ps_hdr : format == DXGI_FORMAT_R16G16B16A16_FLOAT ? g.ps_linear : g.ps;
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.BlendState.RenderTarget[0] = {TRUE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_OP_ADD,
                                    D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE};
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = format;
    d.SampleDesc.Count = 1;
    TRY(g.device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&c.pipeline)));
    c.format = format;
    return true;
}

// Moves on to the browser's newest picture if it is whole, and hands back the slots no frame reads any more.
void choose_picture()
{
    for (int slot = 0; slot < kSlots; ++slot) {
        if (slot == g.current || !(g_shared->held >> slot & 1))
            continue;
        bool free = true;
        for (const PerChain& c : g_chains)
            free = free && (!c.fence || c.fence->GetCompletedValue() >= c.slot_used[slot]);
        if (free)
            g_shared->held &= ~(1u << slot);
    }
    const std::uint32_t latest = g_shared->latest;
    const int slot = static_cast<int>(latest & 0xFF);
    if (!latest || latest >> 8 != g.pictures.generation || slot == g.current || slot >= kSlots || !g.browser)
        return;
    // Held first, then looked at again: the browser reuses a slot only if it is neither the newest nor held.
    const bool mine = g_shared->held.fetch_or(1u << slot) >> slot & 1;
    if (g_shared->latest != latest || g.browser->GetCompletedValue() < g_shared->ready[slot]) {
        if (!mine)
            g_shared->held &= ~(1u << slot);
        return; // the next frame will do
    }
    g.current = slot;
}

bool draw(PerChain& c, ID3D12CommandQueue* queue, ID3D12Resource* target)
{
    HRESULT result;
    const D3D12_RESOURCE_DESC shape = target->GetDesc();
    DXGI_FORMAT format = shape.Format; // a typeless buffer is drawn to as its plain kind
    format = format == DXGI_FORMAT_R8G8B8A8_TYPELESS       ? DXGI_FORMAT_R8G8B8A8_UNORM
             : format == DXGI_FORMAT_B8G8R8A8_TYPELESS     ? DXGI_FORMAT_B8G8R8A8_UNORM
             : format == DXGI_FORMAT_R10G10B10A2_TYPELESS  ? DXGI_FORMAT_R10G10B10A2_UNORM
             : format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                           : format;
    if (shape.SampleDesc.Count != 1 || !make_chain(c, queue) || !make_pipeline(c, format))
        return false;

    const unsigned frame = ++c.frame % kFrames;
    if (c.fence->GetCompletedValue() < c.frame_sent[frame]) {
        if (FAILED(c.fence->SetEventOnCompletion(c.frame_sent[frame], c.done)) || WaitForSingleObject(c.done, 100) != WAIT_OBJECT_0)
            return false; // this frame goes without the page
    }
    if (c.frame_sent[frame]) { // the time this slot's last drawing took on the GPU
        const D3D12_RANGE all{frame * 2 * sizeof(UINT64), (frame * 2 + 2) * sizeof(UINT64)}, none{};
        UINT64* times = nullptr;
        if (SUCCEEDED(c.times->Map(0, &all, reinterpret_cast<void**>(&times)))) {
            c.gpu_ms += static_cast<double>(times[frame * 2 + 1] - times[frame * 2]) * 1000 / static_cast<double>(c.clock_rate);
            ++c.timed;
            c.times->Unmap(0, &none);
        }
    }

    TRY(c.allocator[frame]->Reset());
    TRY(c.list->Reset(c.allocator[frame], c.pipeline));
    if (!g.cursors_in) {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
        const D3D12_RESOURCE_DESC about = g.cursors->GetDesc();
        g.device->GetCopyableFootprints(&about, 0, 1, 0, &foot, nullptr, nullptr, nullptr);
        D3D12_TEXTURE_COPY_LOCATION from{g.cursors_from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}, into{g.cursors, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        from.PlacedFootprint = foot;
        c.list->CopyTextureRegion(&into, 0, 0, 0, &from, nullptr);
        D3D12_RESOURCE_BARRIER turn{};
        turn.Transition = {g.cursors, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        c.list->ResourceBarrier(1, &turn);
        g.cursors_in = true;
    }
    D3D12_RENDER_TARGET_VIEW_DESC onto{};
    onto.Format = format;
    onto.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = c.target->GetCPUDescriptorHandleForHeapStart();
    g.device->CreateRenderTargetView(target, &onto, rtv);
    const D3D12_VIEWPORT port{0, 0, static_cast<float>(shape.Width), static_cast<float>(shape.Height), 0, 1};
    const D3D12_RECT cut{0, 0, static_cast<LONG>(shape.Width), static_cast<LONG>(shape.Height)};
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {target, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
    c.list->EndQuery(c.clock, D3D12_QUERY_TYPE_TIMESTAMP, frame * 2);
    c.list->ResourceBarrier(1, &barrier);
    c.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    c.list->RSSetViewports(1, &port);
    c.list->RSSetScissorRects(1, &cut);
    c.list->SetGraphicsRootSignature(g.root);
    c.list->SetDescriptorHeaps(1, &g.views);
    c.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    auto put = [&](int texture, const float (&where)[8]) {
        D3D12_GPU_DESCRIPTOR_HANDLE view = g.views->GetGPUDescriptorHandleForHeapStart();
        view.ptr += static_cast<UINT64>(texture) * g.view_size;
        c.list->SetGraphicsRootDescriptorTable(0, view);
        c.list->SetGraphicsRoot32BitConstants(1, 8, where, 0);
        c.list->DrawInstanced(4, 1, 0, 0);
    };
    put(g.current, {0, 0, 1, 1, 0, 0, 1, 1});
    float x, y;
    if (const int i = g_shape; i < static_cast<int>(Shape::count) && input_cursor(x, y)) {
        // As large as on a desktop at 1080 lines, and in step with the game's above that.
        const float wide = static_cast<float>(shape.Width), high = static_cast<float>(shape.Height), scale = std::max(1.f, high / 1080);
        const float left = x - g_hot[i].x * scale, top = y - g_hot[i].y * scale, size = kCell * scale, count = static_cast<float>(Shape::count);
        put(kSlots, {left / wide, top / high, (left + size) / wide, (top + size) / high, i / count, 0, (i + 1) / count, 1});
    }
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    c.list->ResourceBarrier(1, &barrier);
    c.list->EndQuery(c.clock, D3D12_QUERY_TYPE_TIMESTAMP, frame * 2 + 1);
    c.list->ResolveQueryData(c.clock, D3D12_QUERY_TYPE_TIMESTAMP, frame * 2, 2, c.times, frame * 2 * sizeof(UINT64));
    TRY(c.list->Close());
    ID3D12CommandList* const lists[] = {c.list};
    queue->ExecuteCommandLists(1, lists);
    TRY(queue->Signal(c.fence, ++c.sent));
    c.frame_sent[frame] = c.slot_used[g.current] = c.sent;
    return true;
}

void present(int index, const frame_hook::Chain& chain, ID3D12Resource* target)
{
    PerChain& c = g_chains[index];
    ++c.presents;
    const D3D12_RESOURCE_DESC shape = target->GetDesc();
    g_shared->width = static_cast<std::uint32_t>(shape.Width);
    g_shared->height = shape.Height;
    if (g_failed || !g.root)
        return;
    LARGE_INTEGER from, till, rate;
    QueryPerformanceCounter(&from);
    choose_picture();
    if (g.current >= 0 && draw(c, chain.queue, target))
        ++c.drawn;
    QueryPerformanceCounter(&till);
    QueryPerformanceFrequency(&rate);
    c.cpu_ms += static_cast<double>(till.QuadPart - from.QuadPart) * 1000 / static_cast<double>(rate.QuadPart);
}

void resize(int index) { idle(g_chains[index]); }

} // namespace

void draw_follow()
{
    const std::uint32_t generation = g_shared->latest >> 8;
    auto held = frame_hook::hold();
    if (!g.root || !generation || generation == g.pictures.generation)
        return;
    auto open = [&](const std::wstring& name, auto** out) {
        HANDLE handle = nullptr;
        HRESULT result = g.device->OpenSharedHandleByName(name.c_str(), GENERIC_ALL, &handle);
        if (SUCCEEDED(result)) {
            result = g.device->OpenSharedHandle(handle, IID_PPV_ARGS(out));
            CloseHandle(handle);
        }
        return result;
    };
    const unsigned long self = GetCurrentProcessId();
    HRESULT result = g.browser ? S_OK : open(shared_name(self, L"fence"), &g.browser);
    drop_pictures();
    for (int i = 0; i < kSlots && SUCCEEDED(result); ++i)
        result = open(shared_name(self, L"picture", generation, i), &g.pictures.slot[i]);
    if (FAILED(result)) {
        static int said = 0;
        if (!said++)
            say("the browser's textures could not be opened yet: 0x%08lX", static_cast<unsigned long>(result));
        drop_pictures();
        return; // tried again shortly: the browser may have moved on to a newer size
    }
    for (int i = 0; i < kSlots; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE view = g.views->GetCPUDescriptorHandleForHeapStart();
        view.ptr += static_cast<SIZE_T>(i) * g.view_size;
        g.device->CreateShaderResourceView(g.pictures.slot[i], nullptr, view);
    }
    g.pictures.generation = generation;
    const D3D12_RESOURCE_DESC shape = g.pictures.slot[0]->GetDesc();
    say("showing the browser's pictures: %llux%u, format %d", shape.Width, shape.Height, static_cast<int>(shape.Format));
}

void draw_report(double seconds)
{
    static std::uint64_t paints_before = 0, dropped_before = 0;
    const std::uint64_t paints = g_shared->paints, dropped = g_shared->dropped;
    auto held = frame_hook::hold();
    for (int i = 0; i < frame_hook::kChains; ++i) {
        PerChain& c = g_chains[i];
        if (!c.presents)
            continue;
        say("swap chain %d: %.1f presents/s, page in %u of %u; a draw takes %.3f ms on the GPU, %.3f ms on the CPU; page painted %.1f/s, %.1f/s skipped", i, c.presents / seconds,
            c.drawn, c.presents, c.timed ? c.gpu_ms / c.timed : 0.0, c.drawn ? c.cpu_ms / c.drawn : 0.0,
            static_cast<double>(paints - paints_before) / seconds, static_cast<double>(dropped - dropped_before) / seconds);
        c.presents = c.drawn = c.timed = 0;
        c.gpu_ms = c.cpu_ms = 0;
    }
    paints_before = paints;
    dropped_before = dropped;
}

bool draw_start() { return frame_hook::install({&made, &forget, &present, &resize}); }

bool draw_card(LUID& card)
{
    auto held = frame_hook::hold();
    card = g_luid;
    return g_device_known;
}

void draw_browser_gone()
{
    auto held = frame_hook::hold();
    drop_pictures();
    drop(g.browser);
    g_shared->latest = 0;
}

void draw_cursor_shape(int shape) { g_shape = std::clamp(shape, 0, static_cast<int>(Shape::none)); }
