// A callback in every frame the process presents with Direct3D 12, by function-table hooks of our own.
//
// The hook is x3Console's (frame.cpp there), made a header that stands alone so both mods can use one:
// x3Console is to move to it once it has been seen working in the game.
//
// The DXGI factory's CreateSwapChainForHwnd is replaced in the factory's function table (one table for every
// factory of the process, so patching a factory of ours catches the runner's, and Streamline's own call
// beneath its wrapper). The swap chain it returns gets Present, Present1, ResizeBuffers and ResizeBuffers1
// replaced the same way. Other mods that hook the same slots chain: each calls what it found there.
// With frame generation there is more than one swap chain; which of them shows is not ours to guess.
#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>

#include <mutex>

namespace frame_hook {

struct Chain {
    IDXGISwapChain* chain; // not held: a key to know it by
    ID3D12CommandQueue* queue;
};
constexpr int kChains = 4;

// All are called one at a time, with the hook's lock held. `index` is below kChains and names the swap chain.
struct Callbacks {
    void (*made)(int index, const Chain& chain);                              // a new swap chain, perhaps in an old one's place
    void (*forget)(int index);                                                // it is about to be replaced: finish its work, let go of its things
    void (*present)(int index, const Chain& chain, ID3D12Resource* target);   // the back buffer about to be shown, in the PRESENT state
    void (*resize)(int index);                                                // finish its work: the buffers are about to go
};

namespace detail {
constexpr int kSlots[] = {8, 13, 22, 39}; // IDXGISwapChain's Present, ResizeBuffers; Present1; ResizeBuffers1
constexpr GUID kStreamlineInner = {0xADEC44E2, 0x61F0, 0x45C3, {0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF}};
struct Table {
    void** table;
    void* was[4];
};
inline Table tables[8];
inline void* create_was = nullptr;
inline std::mutex lock;
inline Chain chains[kChains];
inline unsigned next = 0;
inline Callbacks to{};

inline void* patch(void** table, int slot, void* ours)
{
    DWORD old = 0;
    if (table[slot] == ours || !VirtualProtect(table + slot, sizeof(void*), PAGE_READWRITE, &old))
        return nullptr;
    void* const was = table[slot];
    table[slot] = ours;
    VirtualProtect(table + slot, sizeof(void*), old, &old);
    return was;
}

inline void* was(void* object, int which)
{
    void** const table = *static_cast<void***>(object);
    for (const Table& t : tables)
        if (t.table == table)
            return t.was[which];
    return nullptr;
}

inline int know(IDXGISwapChain* chain)
{
    for (int i = 0; i < kChains; ++i)
        if (chains[i].chain == chain)
            return i;
    return -1;
}

inline void before_present(IDXGISwapChain* chain)
{
    std::lock_guard held(lock);
    const int index = know(chain);
    if (index < 0)
        return;
    IDXGISwapChain3* chain3 = nullptr;
    ID3D12Resource* target = nullptr; // not kept past this frame: the runner resizes only when no buffer is held
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain3))))
        return;
    if (SUCCEEDED(chain3->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)))) {
        to.present(index, chains[index], target);
        target->Release();
    }
    chain3->Release();
}

inline HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* self, UINT sync, UINT flags)
{
    if (!(flags & DXGI_PRESENT_TEST))
        before_present(self);
    return static_cast<HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT)>(was(self, 0))(self, sync, flags);
}

inline HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain1* self, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters)
{
    if (!(flags & DXGI_PRESENT_TEST))
        before_present(self);
    return static_cast<HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*)>(was(self, 2))(self, sync, flags, parameters);
}

inline void before_resize(IDXGISwapChain* chain)
{
    std::lock_guard held(lock);
    if (const int index = know(chain); index >= 0)
        to.resize(index);
}

inline HRESULT STDMETHODCALLTYPE resize(IDXGISwapChain* self, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
{
    before_resize(self);
    return static_cast<HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT)>(was(self, 1))(self, count, width, height, format, flags);
}

inline HRESULT STDMETHODCALLTYPE resize1(IDXGISwapChain3* self, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT* masks, IUnknown* const* queues)
{
    before_resize(self);
    return static_cast<HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*)>(was(self, 3))(
        self, count, width, height, format, flags, masks, queues);
}

inline void adopt(IDXGISwapChain1* chain, IUnknown* maker)
{
    IUnknown* inner = nullptr; // Streamline wraps the queue; this asks its wrapper for the real one
    // shortcut: whether that query adds a reference is not documented, so the inner pointer is never released: at most one reference lost per swap chain.
    if (FAILED(maker->QueryInterface(kStreamlineInner, reinterpret_cast<void**>(&inner))) || !inner)
        inner = maker;
    ID3D12CommandQueue* queue = nullptr;
    if (FAILED(inner->QueryInterface(IID_PPV_ARGS(&queue))))
        return; // Direct3D 11 or other: not the game's
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        queue->Release();
        return;
    }
    std::lock_guard held(lock);
    int index = know(chain); // an old entry at this address was another's
    if (index < 0)
        index = static_cast<int>(next++ % kChains);
    if (chains[index].queue) {
        to.forget(index);
        chains[index].queue->Release();
    }
    chains[index] = {chain, queue};
    to.made(index, chains[index]);

    void** const table = *reinterpret_cast<void***>(chain);
    void* const ours[] = {&present, &resize, &present1, &resize1};
    for (Table& t : tables) {
        if (t.table == table)
            break; // patched already
        if (!t.table) {
            // The slots are filled before the table is known by, so a hook never finds its slot empty.
            for (int i = 0; i < 4; ++i)
                t.was[i] = table[kSlots[i]];
            t.table = table;
            for (int i = 0; i < 4; ++i)
                patch(table, kSlots[i], ours[i]);
            break;
        }
    }
}

inline HRESULT STDMETHODCALLTYPE create(IDXGIFactory2* self, IUnknown* maker, HWND window, const DXGI_SWAP_CHAIN_DESC1* shape, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full,
                                        IDXGIOutput* output, IDXGISwapChain1** out)
{
    const HRESULT result =
        static_cast<HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**)>(
            create_was)(self, maker, window, shape, full, output, out);
    if (SUCCEEDED(result) && out && *out && maker)
        adopt(*out, maker);
    return result;
}
} // namespace detail

// Hooks the making of swap chains, once, before the game makes its own. False if it could not.
inline bool install(const Callbacks& callbacks)
{
    IDXGIFactory2* factory = nullptr;
    if (detail::create_was || FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        return false;
    detail::to = callbacks;
    void** const table = *reinterpret_cast<void***>(factory);
    detail::create_was = table[15]; // IDXGIFactory2::CreateSwapChainForHwnd; known before the hook can be called
    const bool done = detail::patch(table, 15, &detail::create) != nullptr;
    factory->Release();
    return done;
}

// For work off the frame that must not meet a callback.
inline std::unique_lock<std::mutex> hold() { return std::unique_lock(detail::lock); }

} // namespace frame_hook
