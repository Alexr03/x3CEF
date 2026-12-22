// A "game" for the tests: a Direct3D 12 swap chain on a window that is never shown, cleared to a dark red and
// presented with x3CEF loaded, and read back.
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(what)                                           \
    if (!(what)) {                                            \
        std::printf("FAILED line %d: %s\n", __LINE__, #what); \
        std::fflush(stdout);                                  \
        std::_Exit(1);                                        \
    }

static ID3D12Device* device;
static ID3D12CommandQueue* queue;
static ID3D12CommandAllocator* allocator;
static ID3D12GraphicsCommandList* list;
static ID3D12DescriptorHeap* views;
static ID3D12Fence* fence;
static UINT64 sent;
static IDXGISwapChain3* chain;
static bool hdr;

static void run_and_wait()
{
    static const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(SUCCEEDED(list->Close()));
    ID3D12CommandList* const lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(SUCCEEDED(queue->Signal(fence, ++sent)) && SUCCEEDED(fence->SetEventOnCompletion(sent, done)));
    CHECK(WaitForSingleObject(done, 5000) == WAIT_OBJECT_0);
    CHECK(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator, nullptr)));
}

static void turn(ID3D12Resource* what, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {what, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &barrier);
}

struct Picture {
    int width, height;
    std::vector<std::array<float, 3>> pixels;
    const std::array<float, 3>& at(int x, int y) const { return pixels[static_cast<std::size_t>(y) * width + x]; }
};

// The "game's" frame, a dark red, then Present, where x3CEF draws; the presented buffer is read back when asked.
static Picture frame(bool read)
{
    ID3D12Resource* shown = nullptr;
    CHECK(SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&shown))));
    const float red[] = {0.5f, 0, 0, 1};
    turn(shown, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    device->CreateRenderTargetView(shown, nullptr, views->GetCPUDescriptorHandleForHeapStart());
    list->ClearRenderTargetView(views->GetCPUDescriptorHandleForHeapStart(), red, 0, nullptr);
    turn(shown, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    run_and_wait();
    CHECK(SUCCEEDED(chain->Present(1, 0)));
    Picture picture{};
    if (read) {
        const D3D12_RESOURCE_DESC texture = shown->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
        UINT64 bytes = 0;
        device->GetCopyableFootprints(&texture, 0, 1, 0, &foot, nullptr, nullptr, &bytes);
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = bytes;
        buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES readback{D3D12_HEAP_TYPE_READBACK};
        ID3D12Resource* copy = nullptr;
        CHECK(SUCCEEDED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&copy))));
        D3D12_TEXTURE_COPY_LOCATION from{shown, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, into{copy, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        into.PlacedFootprint = foot;
        turn(shown, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyTextureRegion(&into, 0, 0, 0, &from, nullptr);
        turn(shown, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        run_and_wait();
        const unsigned char* data = nullptr;
        CHECK(SUCCEEDED(copy->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&data)))));
        picture = {static_cast<int>(texture.Width), static_cast<int>(texture.Height), {}};
        for (int y = 0; y < picture.height; ++y)
            for (int x = 0; x < picture.width; ++x) {
                unsigned v;
                std::memcpy(&v, data + foot.Offset + static_cast<std::size_t>(y) * foot.Footprint.RowPitch + x * 4, 4);
                if (hdr)
                    picture.pixels.push_back({(v & 1023) / 1023.f, (v >> 10 & 1023) / 1023.f, (v >> 20 & 1023) / 1023.f});
                else
                    picture.pixels.push_back({(v & 255) / 255.f, (v >> 8 & 255) / 255.f, (v >> 16 & 255) / 255.f});
            }
        copy->Release();
    }
    shown->Release();
    return picture;
}

static bool near_to(const std::array<float, 3>& is, const std::array<float, 3>& want)
{
    for (int i = 0; i < 3; ++i)
        if (std::fabs(is[i] - want[i]) > 0.03f)
            return false;
    return true;
}

// The page's own blue, #0080ff, as the format should hold it: as it is, or in HDR10 through Rec. 2020 and PQ at 200 nits.
static std::array<float, 3> blue()
{
    if (!hdr)
        return {0, 128 / 255.f, 1};
    const double g = std::pow(128 / 255.0, 2.2), to[3][3] = {{0.6274, 0.3293, 0.0433}, {0.0691, 0.9195, 0.0114}, {0.0164, 0.0880, 0.8956}};
    std::array<float, 3> out{};
    for (int i = 0; i < 3; ++i) {
        const double p = std::pow((to[i][1] * g + to[i][2]) * 200 / 10000, 2610.0 / 16384);
        out[i] = static_cast<float>(std::pow((3424.0 / 4096 + 2413.0 / 128 * p) / (1 + 2392.0 / 128 * p), 2523.0 / 32));
    }
    return out;
}

static void start_game(int width, int height)
{
    ID3D12Debug* debug = nullptr;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        debug->EnableDebugLayer();
    std::printf("debug layer: %s\n", debug ? "on" : "not installed");
    WNDCLASSW type{};
    type.lpfnWndProc = &DefWindowProcW;
    type.lpszClassName = L"x3CefFrameTest";
    RegisterClassW(&type);
    const HWND window = CreateWindowExW(0, type.lpszClassName, L"", WS_POPUP, 0, 0, width, height, nullptr, nullptr, nullptr, nullptr); // never shown
    CHECK(window);
    CHECK(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
    const D3D12_COMMAND_QUEUE_DESC direct{D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(SUCCEEDED(device->CreateCommandQueue(&direct, IID_PPV_ARGS(&queue))));
    CHECK(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    CHECK(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list))));
    CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
    const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    CHECK(SUCCEEDED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views))));
    IDXGIFactory2* factory = nullptr;
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    DXGI_SWAP_CHAIN_DESC1 shape{};
    shape.Width = static_cast<UINT>(width);
    shape.Height = static_cast<UINT>(height);
    shape.Format = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    shape.SampleDesc.Count = 1;
    shape.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    shape.BufferCount = 2;
    shape.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; // a presented buffer keeps its picture, to be read back
    IDXGISwapChain1* chain1 = nullptr;
    CHECK(SUCCEEDED(factory->CreateSwapChainForHwnd(queue, window, &shape, nullptr, nullptr, &chain1)));
    CHECK(SUCCEEDED(chain1->QueryInterface(IID_PPV_ARGS(&chain))));
    chain1->Release(); // it shares chain's buffers' count
}

static void resize_game(int width, int height) { CHECK(SUCCEEDED(chain->ResizeBuffers(2, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0))); }

static void save(const Picture& picture, const char* name)
{
    if (FILE* file = std::fopen(name, "wb")) {
        std::fprintf(file, "P6 %d %d 255\n", picture.width, picture.height);
        for (const auto& p : picture.pixels)
            for (float v : p)
                std::fputc(static_cast<int>(v * 255), file);
        std::fclose(file);
    }
}

[[noreturn]] static void end_game()
{
    int complaints = 0;
    ID3D12InfoQueue* said = nullptr;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&said))))
        for (UINT64 i = 0; i < said->GetNumStoredMessages(); ++i) {
            SIZE_T size = 0;
            said->GetMessage(i, nullptr, &size);
            auto* message = static_cast<D3D12_MESSAGE*>(std::malloc(size));
            if (SUCCEEDED(said->GetMessage(i, message, &size)) && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING && ++complaints)
                std::printf("Direct3D: %s\n", message->pDescription);
            std::free(message);
        }
    CHECK(complaints == 0);
    std::puts("ok");
    std::fflush(stdout);
    std::_Exit(0); // x3CEF's threads are still at work, as in a game that is closed
}
