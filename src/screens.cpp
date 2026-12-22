// Pages on screens in the world: the game's side. Each has a texture of the game's, into which the browser's newest
// picture is copied, and draws it onto the props it was put on. The rest of x3CEF needs nothing of the game's; this
// calls its functions at fixed addresses, so on another build it is off and says so. How each was found: docs/dui.md.
// Everything that touches the game runs inside the mod's x3cef_poll, x3cef_screen_put and so on, on its tick.
#include "x3cef.hpp"

#include <psapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kImageSize = 0xB06D000, kBuild = 1794606036; // 1.0.2.1

// Handlers of script natives, and functions of the game's. RVAs.
namespace at {
constexpr std::uint32_t allocate = 0x3C052D0, deallocate = 0x3C06EF0, bind = 0x3C17F90, draw_on = 0x44C3F40, sprite = 0x3C07B10, model = 0x3C0A460;
constexpr std::uint32_t natives_lock = 0xAAD44E0, leave_lock = 0x4D9DAB0;
constexpr std::uint32_t render_id = 0x9E24988;                                                           // what draw_on set last
constexpr std::uint32_t loader = 0x78D5450, request = 0x274DD60, ready = 0x274E030, failed = 0x274E0A0, release = 0x274D7F0; // pictures in memory
constexpr std::uint32_t lookup = 0x3C2B660, lock = 0x5121690, unlock = 0x4E8ABE0;                        // textures
}

struct Entity {
    std::uint64_t a = 0, b = 0;
    bool operator==(const Entity&) const = default;
};
struct Area {
    float x = 0, y = 0, w = 1, h = 1;
    bool operator==(const Area&) const = default;
};

// The low half of MurmurHash3 x64 128 (seed 0): the game's name for models and texture dictionaries.
constexpr std::uint64_t name64(std::string_view text)
{
    constexpr std::uint64_t c1 = 0x87c37b91114253d5, c2 = 0x4cf5ad432745937f;
    std::uint64_t h1 = 0, h2 = 0;
    auto word = [&](std::size_t from, std::size_t count) {
        std::uint64_t k = 0;
        for (std::size_t i = 0; i < count; ++i)
            k |= static_cast<std::uint64_t>(static_cast<unsigned char>(text[from + i])) << (8 * i);
        return k;
    };
    auto first = [&](std::uint64_t k) { return std::rotl(k * c1, 31) * c2; };
    auto second = [&](std::uint64_t k) { return std::rotl(k * c2, 33) * c1; };
    std::size_t from = 0;
    for (; from + 16 <= text.size(); from += 16) {
        h1 = (std::rotl(h1 ^ first(word(from, 8)), 27) + h2) * 5 + 0x52dce729;
        h2 = (std::rotl(h2 ^ second(word(from + 8, 8)), 31) + h1) * 5 + 0x38495ab5;
    }
    const std::size_t rest = text.size() - from;
    if (rest > 8)
        h2 ^= second(word(from + 8, rest - 8));
    if (rest)
        h1 ^= first(word(from, rest < 8 ? rest : 8));
    h1 ^= text.size(), h2 ^= text.size();
    h1 += h2, h2 += h1;
    auto mix = [](std::uint64_t k) {
        k = (k ^ k >> 33) * 0xff51afd7ed558ccd;
        k = (k ^ k >> 33) * 0xc4ceb9fe1a85ec53;
        return k ^ k >> 33;
    };
    return mix(h1) + mix(h2);
}
static_assert(name64("prop_am_tv_01a") == 0x7B6178E02AEE5083 && name64("le_screen_tv_16x9_02a") == 0xD0DA91E7FD8CD114);

constexpr std::uint32_t name32(std::string_view text)
{
    std::uint32_t h = 0;
    for (const char c : text) {
        h += static_cast<unsigned char>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

// Models that show only a part of what is drawn for them, measured from a picture of the game.
constexpr std::pair<std::uint64_t, Area> kAreas[] = {{name64("prop_am_tv_01a"), {0, 0.25f, 1, 0.5625f}}, {name64("prop_am_tv_04b"), {0, 0.4375f, 1, 0.5625f}}};

std::uintptr_t g_base = 0;

struct Frame {
    std::uint64_t* arguments;
    std::uint64_t* results;
    std::int32_t count, pad;
};
bool run(std::uint32_t handler, std::uint64_t* arguments, int count, std::uint64_t* results)
{
    // A handler that faults keeps the natives' lock, which would stop every script: owner's thread at +4, depth at +16.
    auto* const lock = reinterpret_cast<std::uint32_t*>(g_base + at::natives_lock);
    const std::uint32_t depth = lock[1] == GetCurrentThreadId() ? lock[4] : 0;
    __try {
        Frame frame{arguments, results, count, 0};
        reinterpret_cast<void (*)(Frame*)>(g_base + handler)(&frame);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        for (int i = 0; i < 16 && lock[1] == GetCurrentThreadId() && lock[4] > depth; ++i)
            reinterpret_cast<void (*)(void*)>(g_base + at::leave_lock)(lock);
        return false;
    }
}
template <class T>
std::uint64_t cell(T value)
{
    std::uint64_t out = 0;
    std::memcpy(&out, &value, sizeof value);
    return out;
}
template <class... A>
std::uint64_t call(std::uint32_t handler, A... arguments)
{
    alignas(32) std::uint64_t cells[] = {cell(arguments)...}; // some handlers move them 32 bytes at a time
    alignas(32) std::uint64_t results[16]{};
    static int faults = 0;
    if (!run(handler, cells, static_cast<int>(sizeof...(arguments)), results) && ++faults < 20)
        say("screens: the game's function at 0x%X faulted", handler);
    return results[0];
}

struct Picture { // what the game's loader is asked with
    std::uint64_t key;
    char name[16]; // short, so inside; the last byte is its length and 0x80
    const unsigned char* bytes;
    std::uint32_t size, scale;
    unsigned char compress, custom, pad[6];
    std::uint64_t decoder[2];
};
static_assert(sizeof(Picture) == 64 && offsetof(Picture, bytes) == 0x18 && offsetof(Picture, compress) == 0x28);

struct Lock {
    unsigned char* memory;
    std::uint32_t row, slice;
    void* resource;
    std::uint32_t size, pad[5];
    void* texture;
    std::uint32_t level;
    unsigned char mode, end[3]; // 1 reads, 2 writes
};
static_assert(sizeof(Lock) == 64 && offsetof(Lock, texture) == 0x30 && offsetof(Lock, mode) == 0x3C);

int ask(const Picture* picture) // the slot; -1 for none
{
    __try {
        int slot = -1;
        void* const loader = *reinterpret_cast<void**>(g_base + at::loader);
        if (loader)
            reinterpret_cast<int (*)(void*, int*, const Picture*)>(g_base + at::request)(loader, &slot, picture);
        return slot;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
int state(int slot) // 1 there, 0 not yet, -1 failed
{
    __try {
        void* const loader = *reinterpret_cast<void**>(g_base + at::loader);
        if (reinterpret_cast<bool (*)(void*, unsigned)>(g_base + at::failed)(loader, static_cast<unsigned>(slot)))
            return -1;
        return reinterpret_cast<bool (*)(void*, unsigned)>(g_base + at::ready)(loader, static_cast<unsigned>(slot));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
void let_go(int slot)
{
    __try {
        reinterpret_cast<void (*)(void*, unsigned)>(g_base + at::release)(*reinterpret_cast<void**>(g_base + at::loader), static_cast<unsigned>(slot));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The texture of that name if it is one of that size, one level, 32 bits; else null, with what it was.
void* texture(std::uint64_t dictionary, std::uint32_t name, int width, int height, unsigned (&was)[5])
{
    __try {
        auto* const found = reinterpret_cast<unsigned char* (*)(std::uint64_t, std::uint32_t)>(g_base + at::lookup)(dictionary, name);
        if (!found)
            return nullptr;
        was[0] = *reinterpret_cast<std::uint16_t*>(found + 0x10), was[1] = *reinterpret_cast<std::uint16_t*>(found + 0x38), was[2] = *reinterpret_cast<std::uint16_t*>(found + 0x3A);
        was[3] = found[0x3F], was[4] = found[0x42];
        return (was[0] & 0x1F80) == 0x980 && was[1] == static_cast<unsigned>(width) && was[2] == static_cast<unsigned>(height) && was[4] == 1 ? found : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Copies between a texture's memory and `bytes`; how many, 0 when it could not be locked.
std::uint32_t copy(void* of, unsigned char* bytes, std::uint32_t most, bool write)
{
    __try {
        Lock lock{};
        lock.texture = of;
        lock.mode = write ? 2 : 1;
        if (!reinterpret_cast<bool (*)(Lock*)>(g_base + at::lock)(&lock) || !lock.memory)
            return 0;
        const std::uint32_t size = lock.size < most ? lock.size : most;
        __try {
            write ? std::memcpy(lock.memory, bytes, size) : std::memcpy(bytes, lock.memory, size);
        } __finally {
            reinterpret_cast<void (*)(Lock*)>(g_base + at::unlock)(&lock);
        }
        return lock.size > most ? 0 : size;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// A PNG, not compressed, whose every pixel says which it is: read back from the texture's memory it shows in what
// order the game keeps the pixels.
std::vector<unsigned char> numbered(int width, int height)
{
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            t[i] = i;
            for (int bit = 0; bit < 8; ++bit)
                t[i] = t[i] & 1 ? 0xEDB88320 ^ t[i] >> 1 : t[i] >> 1;
        }
        return t;
    }();
    std::vector<unsigned char> out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    auto big = [](std::vector<unsigned char>& to, std::uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8)
            to.push_back(static_cast<unsigned char>(v >> shift));
    };
    auto chunk = [&](const char* kind, const std::vector<unsigned char>& data) {
        big(out, static_cast<std::uint32_t>(data.size()));
        const std::size_t from = out.size();
        out.insert(out.end(), kind, kind + 4);
        out.insert(out.end(), data.begin(), data.end());
        std::uint32_t crc = ~0u;
        for (std::size_t i = from; i < out.size(); ++i)
            crc = table[(crc ^ out[i]) & 0xFF] ^ crc >> 8;
        big(out, ~crc);
    };
    std::vector<unsigned char> head;
    big(head, static_cast<std::uint32_t>(width));
    big(head, static_cast<std::uint32_t>(height));
    head.insert(head.end(), {8, 6, 0, 0, 0}); // 8 bits, RGBA
    chunk("IHDR", head);
    std::vector<unsigned char> rows;
    rows.reserve(static_cast<std::size_t>(height) * (1 + width * 4));
    for (int y = 0, n = 0; y < height; ++y) {
        rows.push_back(0);
        for (int x = 0; x < width; ++x, ++n)
            rows.insert(rows.end(), {static_cast<unsigned char>(n >> 16), static_cast<unsigned char>(n >> 8), static_cast<unsigned char>(n), 255});
    }
    std::vector<unsigned char> stream{0x78, 0x01};
    stream.reserve(rows.size() + rows.size() / 65535 * 5 + 16);
    std::uint32_t a = 1, b = 0;
    for (std::size_t from = 0; from < rows.size();) {
        const std::size_t length = std::min<std::size_t>(65535, rows.size() - from);
        stream.insert(stream.end(), {static_cast<unsigned char>(from + length == rows.size()), static_cast<unsigned char>(length), static_cast<unsigned char>(length >> 8),
                                     static_cast<unsigned char>(~length), static_cast<unsigned char>(~length >> 8)});
        stream.insert(stream.end(), rows.begin() + static_cast<std::ptrdiff_t>(from), rows.begin() + static_cast<std::ptrdiff_t>(from + length));
        from += length;
    }
    for (const unsigned char byte : rows)
        a = (a + byte) % 65521, b = (b + a) % 65521;
    big(stream, b << 16 | a);
    chunk("IDAT", stream);
    chunk("IEND", {});
    return out;
}

struct Target {
    Area area;
    int id;
};
struct Put {
    Entity entity;
    Area area;
};
struct Screen {
    int id = 0, width = 0, height = 0;
    HANDLE section = nullptr;
    ScreenBlock* block = nullptr;
    std::vector<unsigned char> png; // the loader reads it later
    std::uint64_t dictionary = 0;
    std::uint32_t name = 0;
    int slot = -1;
    void* texture = nullptr;
    enum { asked, live, broken } now = asked;
    bool swapped = false; // red first in the texture
    std::uint32_t shown = 0;
    std::vector<Target> targets;
    std::vector<Put> puts;

    ~Screen()
    {
        for (const Put& p : puts)
            for (int part = 0; part < 4; ++part)
                call(at::bind, p.entity.a, p.entity.b, part, -1);
        for (const Target& t : targets)
            call(at::deallocate, t.id);
        if (slot >= 0)
            let_go(slot);
        if (block)
            UnmapViewOfFile(block);
        if (section)
            CloseHandle(section);
    }
};
std::recursive_mutex g_screens_lock;
auto& g_screens = *new std::map<std::string, std::unique_ptr<Screen>>; // never taken down with the process: that would call the game as it ends

Screen* find(const char* name)
{
    const auto found = name ? g_screens.find(name) : g_screens.end();
    return found == g_screens.end() ? nullptr : found->second.get();
}

// Waits for the texture and learns its order.
void prepare(const std::string& name, Screen& s)
{
    const int now = state(s.slot);
    if (!now)
        return;
    s.now = Screen::broken;
    unsigned was[5]{};
    s.texture = now > 0 ? texture(s.dictionary, s.name, s.width, s.height, was) : nullptr;
    if (!s.texture) {
        say("%s: the game made no texture for it (state %d; flags 0x%X, %u x %u, format %u, %u levels)", name.c_str(), now, was[0], was[1], was[2], was[3], was[4]);
        return;
    }
    const std::uint32_t most = screen_bytes(s.width, s.height), pixels = static_cast<std::uint32_t>(s.width * s.height);
    std::vector<unsigned char> memory(most);
    const std::uint32_t size = copy(s.texture, memory.data(), most, false);
    std::uint32_t* const order = screen_order(s.block);
    for (const bool swapped : {false, true}) {
        std::fill_n(order, pixels, ~0u);
        std::uint32_t found = 0;
        for (std::uint32_t i = 0; i < size / 4; ++i) {
            const unsigned char* p = memory.data() + i * 4;
            const std::uint32_t n = swapped ? static_cast<std::uint32_t>(p[0] << 16 | p[1] << 8 | p[2]) : static_cast<std::uint32_t>(p[2] << 16 | p[1] << 8 | p[0]);
            if (p[3] == 255 && n < pixels && order[n] == ~0u)
                order[n] = i, ++found;
        }
        if (found != pixels)
            continue;
        s.block->size = size;
        s.block->swapped = swapped;
        s.block->ordered = 1;
        to_browser(wire(Kind::order, name, 0));
        s.now = Screen::live;
        s.png = {};
        say("%s: texture ready, format %u, %u bytes, %s", name.c_str(), was[3], size, order[pixels - 1] == pixels - 1 && order[s.width] == static_cast<std::uint32_t>(s.width) ? "in rows" : "in tiles");
        return;
    }
    say("%s: the texture's order was not understood (format %u, %u bytes): nothing will show", name.c_str(), was[3], size);
}

void take_newest(Screen& s)
{
    std::uint32_t latest = s.block->latest;
    if (latest == s.shown)
        return;
    do {
        latest = s.block->latest;
        s.block->held = (latest & 3) + 1;
    } while (s.block->latest != latest); // the browser may have moved on before it saw the hold
    if (copy(s.texture, screen_picture(s.block, s.width, s.height, latest & 3), s.block->size, true))
        s.shown = latest;
    s.block->held = 0;
}

bool draw(const Screen& s, const Area& area)
{
    if (!s.shown)
        return false;
    call(at::sprite, s.dictionary, s.name, area.x + area.w / 2, area.y + area.h / 2, area.w, area.h, 0.0f, 255, 255, 255, 255, 0.0f, 0.0f, 1.0f, 1.0f);
    return true;
}

} // namespace

bool screens_start()
{
    static bool said = false;
    if (g_base)
        return true;
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof modules, &bytes))
        for (DWORD i = 0; i < std::min<DWORD>(1024, bytes / sizeof(HMODULE)); ++i) {
            MODULEINFO info{};
            if (!GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof info) || info.SizeOfImage != kImageSize)
                continue;
            const auto base = reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll);
            const auto* const headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            if (headers->FileHeader.TimeDateStamp == kBuild)
                g_base = base;
        }
    if (!g_base && !std::exchange(said, true))
        say("no screens in the world: they need the game's build 1.0.2.1");
    return g_base != 0;
}

int screen_make(const std::string& name, int width, int height)
{
    static int made = 0;
    std::lock_guard held(g_screens_lock);
    screen_remove(name);
    auto s = std::make_unique<Screen>();
    s->id = ++made;
    s->width = width;
    s->height = height;
    const std::size_t size = screen_block_bytes(width, height);
    s->section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(size), shared_name(GetCurrentProcessId(), L"screen", static_cast<unsigned>(s->id)).c_str());
    s->block = s->section ? static_cast<ScreenBlock*>(MapViewOfFile(s->section, FILE_MAP_ALL_ACCESS, 0, 0, size)) : nullptr;
    if (!s->block) {
        say("%s: no memory for a screen: Windows error %lu", name.c_str(), GetLastError());
        return 0;
    }
    const std::string own = "x3cef_" + std::to_string(s->id);
    s->dictionary = name64(own);
    s->name = name32(own);
    s->png = numbered(width, height);
    Picture picture{};
    picture.key = s->dictionary;
    own.copy(picture.name, 14);
    picture.name[15] = static_cast<char>(own.size() | 0x80);
    picture.bytes = s->png.data();
    picture.size = static_cast<std::uint32_t>(s->png.size());
    picture.scale = picture.compress = 1;
    s->slot = ask(&picture);
    if (s->slot < 0) {
        say("%s: the game's loader took no picture", name.c_str());
        return 0;
    }
    return (g_screens[name] = std::move(s))->id;
}

void screen_remove(const std::string& name)
{
    std::lock_guard held(g_screens_lock);
    g_screens.erase(name);
}

void screen_tick(const char* name)
{
    std::lock_guard held(g_screens_lock);
    Screen* const s = find(name);
    if (!s)
        return;
    if (s->now == Screen::asked)
        prepare(name, *s);
    if (s->now != Screen::live)
        return;
    take_newest(*s);
    if (!s->shown || s->targets.empty())
        return;
    const int before = *reinterpret_cast<const int*>(g_base + at::render_id);
    for (const Target& t : s->targets) {
        call(at::draw_on, t.id);
        draw(*s, t.area);
    }
    call(at::draw_on, before);
}

#define EXPORT extern "C" __declspec(dllexport)

EXPORT int __cdecl x3cef_screen_put(const char* name, const void* entity, const float* area)
{
    std::lock_guard held(g_screens_lock);
    Screen* const s = find(name);
    if (!s || !entity)
        return 0;
    Put put;
    std::memcpy(&put.entity, entity, sizeof put.entity);
    if (put.entity == Entity{})
        return 0;
    if (area) {
        put.area = {area[0], area[1], area[2], area[3]};
    } else {
        const std::uint64_t model = call(at::model, put.entity.a, put.entity.b);
        for (const auto& [known, part] : kAreas)
            if (known == model)
                put.area = part;
    }
    auto target = std::find_if(s->targets.begin(), s->targets.end(), [&](const Target& t) { return t.area == put.area; });
    if (target == s->targets.end()) {
        // A part's target is larger by as much, so that the page keeps its size on it.
        const int id = static_cast<int>(call(at::allocate, static_cast<int>(s->width / std::max(put.area.w, 0.1f)), static_cast<int>(s->height / std::max(put.area.h, 0.1f)), 0x1C, 0));
        if (id == -1) {
            say("%s: the game has no render target left", name);
            return 0;
        }
        say("%s: render target %d", name, id);
        target = s->targets.insert(s->targets.end(), {put.area, id});
    }
    for (int part = 0; part < 4; ++part) // which of its parts a model shows is not told; the others are ignored
        call(at::bind, put.entity.a, put.entity.b, part, target->id);
    std::erase_if(s->puts, [&](const Put& p) { return p.entity == put.entity; });
    s->puts.push_back(put);
    return 1;
}

EXPORT int __cdecl x3cef_screen_take(const char* name, const void* entity)
{
    std::lock_guard held(g_screens_lock);
    Screen* const s = find(name);
    if (!s)
        return 0;
    Entity one;
    if (entity)
        std::memcpy(&one, entity, sizeof one);
    return std::erase_if(s->puts, [&](const Put& p) {
               if (entity && p.entity != one)
                   return false;
               for (int part = 0; part < 4; ++part)
                   call(at::bind, p.entity.a, p.entity.b, part, -1);
               return true;
           }) != 0;
}

EXPORT int __cdecl x3cef_screen_draw(const char* name, float x, float y, float width, float height)
{
    std::lock_guard held(g_screens_lock);
    const Screen* const s = find(name);
    return s && draw(*s, {x, y, width, height});
}

// For the tests: a stand-in for the game's image.
EXPORT void __cdecl x3cef_test_game(void* base)
{
    if (GetEnvironmentVariableW(L"X3CEF_TEST", nullptr, 0))
        g_base = reinterpret_cast<std::uintptr_t>(base);
}
