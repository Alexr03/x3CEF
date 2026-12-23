// Pages on screens in the world: the game's side. Each has a texture made by the game, into which the browser's newest
// picture is copied, and draws it onto the props it was put on. The rest of x3CEF needs nothing of the game's; this
// calls its functions at fixed addresses, so on another build it is off and says so. How each was found: docs/dui.md.
// Everything that touches the game runs inside the mod's x3cef_poll, x3cef_screen_put and so on, on its tick.
#include "x3cef.hpp"

#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kImageSize = 0xB06D000, kBuild = 1794606036; // 1.0.2.1

// Handlers of script natives, and functions of the game's. RVAs.
namespace at {
constexpr std::uint32_t allocate = 0x3C052D0, deallocate = 0x3C06EF0, bind = 0x3C17F90, draw_on = 0x44C3F40, sprite = 0x3C07B10, model = 0x3C0A460, clock_hours = 0x3CD0E10, clock_minutes = 0x3CD0E60;
constexpr std::uint32_t natives_lock = 0xAAD44E0, leave_lock = 0x4D9DAB0;
constexpr std::uint32_t targets_lock = 0x7663CC0, enter_lock = 0x4B40, only_slot = 0x765F6A8, next_slot = 0x765F6AA; // render targets
constexpr std::uint32_t render_id = 0x9E24988;                                                           // what draw_on set last
constexpr std::uint32_t loader = 0x78D5450, request = 0x274DD60, ready = 0x274E030, failed = 0x274E0A0, release = 0x274D7F0; // pictures in memory
constexpr std::uint32_t lookup = 0x3C2B660, make = 0x5204E60, drop = 0x4FB0380, lock = 0x5121690, unlock = 0x4E8ABE0; // textures
constexpr std::uint32_t buckets = 0xAB42F18, bucket_count = 0xAB42F20, nodes = 0xAB42F08, dictionaries = 0xAB42E88, dictionary_at = 0x3B530; // where they are found by name
constexpr std::uint32_t prop_of = 0x350170, screen_record = 0x659D580; // a television's glass
constexpr std::uint32_t own_materials = 0x953A00, find_own = 0x5094FA0, drop_own = 0x5238060, set_texture = 0x4F66840, set_value = 0x4F96890; // a prop's materials, and a copy for it alone
constexpr std::uint32_t fixed_panel = 0x646F9D0, props = 0xABBE7E0, television_of = 0x953850, handle_of = 0x2A6520; // a lit panel that is part of the map: what it can do, where it and all props are found, what it belongs to; and a script's name for a prop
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

// A television lights its picture up about three times too bright for daylight, which turns light colours white:
// measured from a picture of the game, by the same page drawn flat beside it.
// shortcut: one value for every model and hour, a call for the mod to set it when one needs another.
constexpr int kOnProps = 160;

// The game's own lit panels, which it stands in front of its televisions. Their material gives off light by itself.
constexpr std::uint64_t kLit[] = {name64("le_screen_tv_16x9_02a"), name64("le_screen_tv_16x9_03a")};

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
    alignas(32) std::uint64_t cells[sizeof...(arguments) + 1] = {cell(arguments)...}; // some handlers move them 32 bytes at a time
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
    unsigned char mode, end[3]; // 2 writes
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

// Where the dictionary of that name keeps its only texture; null if that is not `texture`.
void** place_of(std::uint64_t dictionary, void* texture)
{
    struct Node {
        std::uint64_t key;
        std::uint32_t index, next;
    };
    struct Dictionary {
        char head[0x30];
        void** textures;
        std::uint16_t count;
    };
    __try {
        std::uint32_t at = (*reinterpret_cast<std::uint32_t**>(g_base + at::buckets))[dictionary % *reinterpret_cast<std::uint32_t*>(g_base + at::bucket_count)];
        const Node* const nodes = *reinterpret_cast<const Node**>(g_base + at::nodes);
        while (at != ~0u && nodes[at].key != dictionary)
            at = nodes[at].next;
        if (at == ~0u)
            return nullptr;
        Dictionary** const found = reinterpret_cast<Dictionary** (*)(void*, std::uint32_t)>(g_base + at::dictionary_at)(reinterpret_cast<void*>(g_base + at::dictionaries), nodes[at].index);
        return found && *found && (*found)->count == 1 && (*found)->textures[0] == texture ? (*found)->textures : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// A texture to write into, in rows, made as the game makes the ones it plays its own videos in: a loaded picture's
// cannot be locked. Null for none.
constexpr unsigned char kFlat = 28, kLight = 29; // red, green, blue, alpha; the second is read as light is, which the lit panels' pictures are
void* make_texture(int width, int height, unsigned char format, const void* pixels)
{
    struct {
        std::uint16_t width, height, depth;
        unsigned char kind, format, tiling, samples, levels, rest[5];
    } const what{static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(height), 1, 1, format, 0, 0, 1, {}};
    static_assert(sizeof what == 16);
    struct {
        const void* pixels;
        std::uint64_t size, none[4];
    } const first{pixels, screen_bytes(width, height), {}};
    alignas(16) const float clear[4]{};
    __try {
        return reinterpret_cast<void* (*)(void*, const void*, unsigned char, int, const void*, int, unsigned char, const void*, void*, void*)>(g_base + at::make)(nullptr, &what, 3, 2, &first, 8, 1, clear, nullptr, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
void drop_texture(void* texture)
{
    __try {
        reinterpret_cast<void (*)(void*)>(g_base + at::drop)(texture);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

constexpr const char* kArrow[] = {"X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X........X", "X.........X", "X......XXXXX", "X...X..X", "X..XX..X", "X.X  X..X", "XX   X..X", "X     X..X", "      X..X", "       XX"};

// Fills the texture with a picture, and the player's cursor on it if x is not negative. Null, or what went wrong.
const char* fill(void* texture, const unsigned char* picture, int width, int height, int x, int y)
{
    __try {
        Lock lock{};
        lock.texture = texture;
        lock.mode = 2;
        if (!reinterpret_cast<bool (*)(Lock*)>(g_base + at::lock)(&lock))
            return "it could not be locked";
        const std::uint32_t row = static_cast<std::uint32_t>(width) * 4;
        const bool fits = lock.memory && lock.row >= row && lock.size >= static_cast<std::uint64_t>(lock.row) * (height - 1) + row;
        __try {
            for (int line = 0; fits && line < height; ++line)
                std::memcpy(lock.memory + static_cast<std::size_t>(line) * lock.row, picture + static_cast<std::size_t>(line) * row, row);
            for (int down = 0; fits && x >= 0 && down < static_cast<int>(std::size(kArrow)) && y + down < height; ++down)
                for (int across = 0; kArrow[down][across] && x + across < width; ++across)
                    if (kArrow[down][across] != ' ')
                        std::memset(lock.memory + static_cast<std::size_t>(y + down) * lock.row + (x + across) * 4, kArrow[down][across] == 'X' ? 0 : 255, 3);
        } __finally {
            reinterpret_cast<void (*)(Lock*)>(g_base + at::unlock)(&lock);
        }
        return fits ? nullptr : "its memory is not as large as it should be";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "the game faulted";
    }
}

// A black PNG, not compressed.
std::vector<unsigned char> black_picture(int width, int height)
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
    const std::size_t size = static_cast<std::size_t>(height) * (1 + width * 4); // each row's filter, 0, and its pixels, 0
    std::vector<unsigned char> stream{0x78, 0x01};
    for (std::size_t from = 0; from < size;) {
        const std::size_t length = std::min<std::size_t>(65535, size - from);
        from += length;
        stream.insert(stream.end(), {static_cast<unsigned char>(from == size), static_cast<unsigned char>(length), static_cast<unsigned char>(length >> 8), static_cast<unsigned char>(~length),
                                     static_cast<unsigned char>(~length >> 8)});
        stream.resize(stream.size() + length);
    }
    big(stream, static_cast<std::uint32_t>(size % 65521) << 16 | 1);
    chunk("IDAT", stream);
    chunk("IEND", {});
    return out;
}

struct Target {
    Area area;
    int id, slot; // -1: the one slot every script shares
};
struct Put {
    Entity entity;
    Area area;
    bool lit = false;
    unsigned char* theirs = nullptr; // the game's own panel in front of that television, which has the page in its place
};
// The native for a new render target always takes the same slot, so a second one would be drawn over the first. Here it
// is told another: one of the 100 the game keeps for its own, numbered in fours, taken as the game takes a new one.
constexpr std::uint16_t kSharedSlot = 32732, kLastSlot = 396;
std::vector<std::pair<int, ULONGLONG>> g_slots; // ours, free again since then. The game may still be clearing one up.
int new_slot(std::uint16_t* next)
{
    for (auto free = g_slots.begin(); free != g_slots.end(); ++free)
        if (GetTickCount64() - free->second > 1000) {
            const int slot = free->first;
            g_slots.erase(free);
            return slot;
        }
    if (*next > kLastSlot || *next % 4)
        return -1;
    *next += 4;
    return *next - 4;
}
Target new_target(const Area& area, int width, int height)
{
    Target made{area, -1, -1};
    void* const lock = reinterpret_cast<void*>(g_base + at::targets_lock);
    auto* const slot = reinterpret_cast<std::uint16_t*>(g_base + at::only_slot);
    reinterpret_cast<void (*)(void*)>(g_base + at::enter_lock)(lock);
    if (*slot == kSharedSlot && (made.slot = new_slot(reinterpret_cast<std::uint16_t*>(g_base + at::next_slot))) >= 0)
        *slot = static_cast<std::uint16_t>(made.slot);
    made.id = static_cast<int>(call(at::allocate, width, height, 0x1C, 0));
    if (made.slot >= 0) {
        *slot = kSharedSlot;
        if (made.id == -1)
            g_slots.emplace_back(std::exchange(made.slot, -1), GetTickCount64());
    }
    reinterpret_cast<void (*)(void*)>(g_base + at::leave_lock)(lock);
    return made;
}

template <class T>
T& in(const void* from, std::ptrdiff_t offset)
{
    return *reinterpret_cast<T*>(reinterpret_cast<std::uintptr_t>(from) + offset);
}
using Bytes = unsigned char*;
Bytes prop_of(const Entity& entity) // null once it is gone
{
    void* const lock = reinterpret_cast<void*>(g_base + at::natives_lock);
    reinterpret_cast<void (*)(void*)>(g_base + at::enter_lock)(lock);
    __try {
        return reinterpret_cast<Bytes (*)(const Entity*)>(g_base + at::prop_of)(&entity);
    } __finally {
        reinterpret_cast<void (*)(void*)>(g_base + at::leave_lock)(lock);
    }
}
bool has_own(Bytes drawn) { return in<unsigned char>(drawn, 0x127) & 0x10; }

// The game's lit panels take no render target from a script: the game lists the models that do, and they are not on it.
// Its own get their picture through the television behind them. For each frame, on a thread of its own, the game remakes
// the copy of a panel's materials it draws with, by a function in the table of what it draws; so a page put in once is
// gone before it shows. Each panel with a page therefore has a table of ours, where that function also puts the page in.
// With the game's table back, a panel shows what it did before.
constexpr std::size_t kRemake = 0x158 / 8, kFunctions = 64;
struct Panel {
    Entity entity;
    Bytes drawn, view;
    const char* wrong;
};
SRWLOCK g_panels_lock = SRWLOCK_INIT;
auto& g_panels = *new std::vector<Panel>;

// How much light a page gives. A panel put up by a script comes out far dimmer than one that is part of the map with the
// same in its material; with these a white page is as bright on both, by eye, and its text still there to read.
constexpr float kScriptsLight = 2.5f, kMapsLight = 0.1f;

// By day the game's eye is set for the sun, and those are too dark: this many times as much, by eye in the same bar.
// shortcut: by the clock, not by how bright it is where the panel hangs; a dark room by day gets a panel that glares.
constexpr float kScriptsDay = 3, kMapsDay = 8;
std::atomic<float> g_day = 0; // 0 by night, 1 by day

float day_at(int hour, int minute)
{
    const float at = hour + minute / 60.0f;
    return std::clamp(std::min(at - 7, 19 - at), 0.0f, 1.0f);
}

// Puts the page in what is drawn in this frame. Null, or what is wrong.
const char* put_in(Bytes drawn, Bytes view, float light)
{
    constexpr std::uint32_t lit_picture = 0xAD65ABA5, lit_how_much = 0x5EEBED48; // "EmissiveTexture", "emissiveMultiplier"
    __try {
        const Bytes own = reinterpret_cast<Bytes (*)(Bytes)>(g_base + (has_own(drawn) ? at::find_own : at::own_materials))(drawn);
        if (!own)
            return "the game gave it no materials of its own";
        const Bytes material = in<Bytes*>(own, 0x10)[0], kind = in<Bytes>(in<Bytes>(material, 0), 0);
        bool there = false;
        for (int n = 0; n < kind[4]; ++n) {
            const Bytes setting = in<Bytes>(kind, 0x50) + 16 * n;
            const std::uint32_t name = in<std::uint32_t>(setting, 0);
            if (name == lit_picture && !setting[12]) {
                reinterpret_cast<void (*)(Bytes, std::uint16_t, unsigned char, Bytes, void*)>(g_base + at::set_texture)(material, in<std::uint16_t>(setting, 8), 0, view, nullptr);
                there = true;
            } else if (name == lit_how_much && setting[12]) {
                reinterpret_cast<void (*)(Bytes, unsigned char, const float*, std::size_t)>(g_base + at::set_value)(material, static_cast<unsigned char>(n + 1), &light, sizeof light);
            }
        }
        return there ? nullptr : "its material has no lit picture";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "the game faulted";
    }
}

using Remake = std::uint64_t (*)(Bytes, void*, void*, void*);
std::uint64_t remake(Bytes drawn, void* entity, void* c, void* d)
{
    Bytes view = nullptr;
    auto one = [&](const Panel& p) { return p.drawn == drawn; };
    AcquireSRWLockShared(&g_panels_lock);
    if (const auto found = std::ranges::find_if(g_panels, one); found != g_panels.end())
        view = found->view;
    ReleaseSRWLockShared(&g_panels_lock);
    const Bytes games = in<Bytes>(in<Bytes>(drawn, 0), -16);
    const std::uint64_t out = reinterpret_cast<Remake*>(games)[kRemake](drawn, entity, c, d);
    const bool maps = reinterpret_cast<std::uintptr_t>(games) == g_base + at::fixed_panel;
    const float day = g_day;
    if (const char* const wrong = view ? put_in(drawn, view, maps ? kMapsLight * std::pow(kMapsDay, day) : kScriptsLight * std::pow(kScriptsDay, day)) : nullptr) {
        AcquireSRWLockExclusive(&g_panels_lock);
        if (const auto found = std::ranges::find_if(g_panels, one); found != g_panels.end())
            found->wrong = wrong;
        ReleaseSRWLockExclusive(&g_panels_lock);
    }
    return out;
}

// Our table for things with that one of the game's: the game's own before it, and one function another. Never freed, for
// the game may be in the middle of using it.
std::map<Bytes, Bytes> g_tables;
Bytes table_for(Bytes games)
{
    Bytes& ours = g_tables[games];
    if (!ours) {
        auto* const table = new std::uint64_t[2 + kFunctions];
        table[0] = reinterpret_cast<std::uint64_t>(games);
        std::memcpy(table + 1, games - 8, 8 * (1 + kFunctions)); // the entry before the first says what class it is
        table[2 + kRemake] = reinterpret_cast<std::uint64_t>(&remake);
        ours = reinterpret_cast<Bytes>(table + 2);
    }
    return ours;
}
bool is_ours(Bytes table)
{
    return std::ranges::any_of(g_tables, [&](const auto& pair) { return pair.second == table; });
}

bool is_panel_of(Bytes prop, Bytes television)
{
    if (prop[0x30] != 4 || (in<std::uint32_t>(prop, 0xB4) & 0x3E) != 0x36 || !in<Bytes>(prop, 0x20))
        return false;
    const std::uint64_t model = in<std::uint64_t>(in<Bytes>(prop, 0x20), 0x60);
    return (model == kLit[0] || model == kLit[1]) && reinterpret_cast<Bytes (*)(Bytes)>(g_base + at::television_of)(prop) == television;
}
// The lit panel the game itself has in front of a television, which no native finds. Null for none.
Bytes panel_of(const Entity& entity)
{
    __try {
        const Bytes television = prop_of(entity), all = *reinterpret_cast<Bytes*>(g_base + at::props);
        const std::uint32_t mask = in<std::uint32_t>(all, 0x30);
        for (std::uint32_t i = 0; television && i < in<std::uint32_t>(all, 12); ++i)
            if (!(~in<std::uint32_t*>(all, 0x28)[i] & mask)) // else there is none in that place
                if (const Bytes prop = in<Bytes>(all, 0) + static_cast<std::size_t>(i) * in<std::uint32_t>(all, 8); is_panel_of(prop, television))
                    return prop;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

Bytes drawn_of(const Put& put) // null when it is gone, or not there to be drawn yet
{
    __try {
        Bytes prop = prop_of(put.entity);
        if (prop && put.theirs)
            prop = is_panel_of(put.theirs, prop) ? put.theirs : nullptr;
        return prop ? in<Bytes>(prop, 0x28) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Has the panel show the texture from its next frame on; again on each tick, for the game may make what it draws anew.
// Null, or what went wrong in the last frame.
const char* dress(const Put& put, void* texture)
{
    const Bytes drawn = drawn_of(put), view = in<Bytes>(texture, 0x28);
    if (!view || in<void*>(view, 8) != texture)
        return "the page's texture is not as expected";
    AcquireSRWLockExclusive(&g_panels_lock);
    auto panel = std::ranges::find(g_panels, put.entity, &Panel::entity);
    if (panel == g_panels.end())
        panel = g_panels.insert(panel, {put.entity, nullptr, nullptr, nullptr});
    panel->drawn = drawn;
    panel->view = view;
    const char* const wrong = std::exchange(panel->wrong, nullptr);
    ReleaseSRWLockExclusive(&g_panels_lock);
    if (drawn && !is_ours(in<Bytes>(drawn, 0)))
        in<Bytes>(drawn, 0) = table_for(in<Bytes>(drawn, 0));
    return wrong;
}
void drop_copy(Bytes drawn)
{
    __try {
        if (has_own(drawn))
            reinterpret_cast<void (*)(Bytes)>(g_base + at::drop_own)(drawn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void undress(const Put& put)
{
    AcquireSRWLockExclusive(&g_panels_lock);
    std::erase_if(g_panels, [&](const Panel& p) { return p.entity == put.entity; });
    ReleaseSRWLockExclusive(&g_panels_lock);
    const Bytes drawn = drawn_of(put);
    if (!drawn || !is_ours(in<Bytes>(drawn, 0)))
        return;
    in<Bytes>(drawn, 0) = in<Bytes>(in<Bytes>(drawn, 0), -16);
    drop_copy(drawn); // the game makes the next as it was before
}

void take_off(const Put& put)
{
    if (put.lit)
        return undress(put);
    for (int part = 0; part < 4; ++part)
        call(at::bind, put.entity.a, put.entity.b, part, -1);
}

// The part of a model's record that says which of its materials take a picture. Null for none.
Bytes picture_record(Bytes prop)
{
    for (Bytes node = in<Bytes>(prop, 0x20) ? in<Bytes>(in<Bytes>(prop, 0x20), 0x10) : nullptr; node; node = in<Bytes>(node, 8))
        if (const Bytes record = in<Bytes>(node, 0); record && in<std::uintptr_t>(record, 0) == g_base + at::screen_record)
            return record;
    return nullptr;
}

struct Near {
    float away;
    Bytes prop;
};
int props_near(const float* at, float radius, Near* out, int most)
{
    int count = 0;
    __try {
        const Bytes all = *reinterpret_cast<Bytes*>(g_base + at::props);
        const std::uint32_t mask = in<std::uint32_t>(all, 0x30);
        for (std::uint32_t i = 0; i < in<std::uint32_t>(all, 12) && count < most; ++i) {
            const Bytes prop = in<Bytes>(all, 0) + static_cast<std::size_t>(i) * in<std::uint32_t>(all, 8);
            if (~in<std::uint32_t*>(all, 0x28)[i] & mask || prop[0x30] != 4)
                continue;
            const float* const place = &in<float>(prop, 0x70); // in its square of 32 metres
            const float x = place[0] + 32.f * in<std::int16_t>(prop, 0x7C) - at[0], y = place[1] + 32.f * in<std::int16_t>(prop, 0x7E) - at[1], z = place[2] - at[2];
            const float away = std::sqrt(x * x + y * y + z * z);
            if (!(away <= radius) || !picture_record(prop))
                continue;
            const std::uint64_t model = in<std::uint64_t>(in<Bytes>(prop, 0x20), 0x60);
            if (model != kLit[0] && model != kLit[1])
                out[count++] = {away, prop};
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}
Entity name_of(Bytes prop)
{
    Entity out;
    void* const lock = reinterpret_cast<void*>(g_base + at::natives_lock);
    reinterpret_cast<void (*)(void*)>(g_base + at::enter_lock)(lock);
    __try {
        reinterpret_cast<void (*)(Bytes, Entity*, int)>(g_base + at::handle_of)(prop, &out, 2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.a = out.b = 0;
    }
    reinterpret_cast<void (*)(void*)>(g_base + at::leave_lock)(lock);
    return out;
}

// The glass of a television, from its model: the middle of its front, its tilt, width and height.
bool fit(const Entity& entity, float (&out)[6])
{
    __try {
        const Bytes prop = prop_of(entity), drawn = prop ? in<Bytes>(prop, 0x28) : nullptr;
        if (!drawn)
            return false;
        int material = -1; // the record names those that take a picture, the screen's first
        if (const Bytes record = picture_record(prop))
            for (int i = 0; i < 8 && material < 0; ++i)
                if (record[0x18 + 16 * i + 2])
                    material = record[0x18 + 16 * i];
        const Bytes mesh = **in<Bytes**>(in<Bytes>(drawn, 8), 0x50);
        const int count = in<std::uint16_t>(mesh, 0x10);
        const float* const boxes = in<float*>(mesh, 0x18) + (count > 1 ? 8 : 0); // the first is all of it
        int glass = -1;
        for (int i = 0; material >= 0 && i < count && glass < 0; ++i)
            if (in<std::uint16_t*>(mesh, 0x20)[i] == material)
                glass = i;
        // prop_am_tv_04a's record names a material no part of it has: its glass is then the flat part shaped like a picture
        for (int i = 0; material >= 0 && glass < 0 && i < count; ++i) {
            const float *const low = boxes + 8 * i, *const high = low + 4, wide = high[0] - low[0], tall = high[2] - low[2];
            if (high[1] - low[1] < 0.01f && wide > 0.3f && wide > 1.2f * tall && wide < 2.5f * tall)
                glass = i;
        }
        if (glass >= 0) {
            const float *const low = boxes + 8 * glass, *const high = low + 4;
            const float deep = high[1] - low[1], tall = high[2] - low[2];
            // shortcut: a box does not tell which way it leans, and every leaning one seen hangs from a ceiling, facing down
            const float tilt = deep > 0.01f ? std::atan2(deep, tall) : 0;
            const float values[6]{(low[0] + high[0]) / 2, tilt > 0 ? (low[1] + high[1]) / 2 : low[1], (low[2] + high[2]) / 2, tilt, high[0] - low[0], std::hypot(tilt > 0 ? deep : 0, tall)};
            std::memcpy(out, values, sizeof out);
            return values[4] > 0.05f && values[4] < 20 && values[5] > 0.05f && values[5] < 20;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Textures no longer used: a frame on its way may still show them for a moment.
std::vector<std::pair<void*, ULONGLONG>> g_leaving;
void drop_old()
{
    std::erase_if(g_leaving, [now = GetTickCount64()](const auto& old) {
        if (now - old.second < 1000)
            return false;
        drop_texture(old.first);
        return true;
    });
}

struct Screen {
    int id = 0, width = 0, height = 0;
    HANDLE section = nullptr;
    ScreenBlock* block = nullptr;
    std::vector<unsigned char> png; // the loader reads it later
    std::uint64_t dictionary = 0;
    std::uint32_t name = 0;
    int slot = -1;
    void *loaded = nullptr, *texture = nullptr; // the loader's, and ours, which stands in its place
    void* light = nullptr;                    // the same picture for the lit panels, once it is on one
    enum { asked, live, broken } now = asked;
    std::uint32_t shown = 0;
    int cursor_x = -1, cursor_y = -1; // as drawn
    std::vector<Target> targets;
    std::vector<Put> puts;
    const char* wrong = nullptr; // with a lit panel, as last said

    ~Screen()
    {
        for (const Put& p : puts)
            take_off(p);
        for (const Target& t : targets) {
            call(at::deallocate, t.id);
            if (t.slot >= 0)
                g_slots.emplace_back(t.slot, GetTickCount64());
        }
        if (texture) {
            if (void** const place = place_of(dictionary, texture))
                *place = loaded; // the loader drops its own
            g_leaving.emplace_back(texture, GetTickCount64());
        }
        if (light)
            g_leaving.emplace_back(light, GetTickCount64());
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

// Waits for the loader, which gives the screen a name to be drawn by, and puts a texture of ours under it.
void prepare(const std::string& name, Screen& s)
{
    const int now = state(s.slot);
    if (!now)
        return;
    s.now = Screen::broken;
    s.png = {};
    unsigned was[5]{};
    s.loaded = now > 0 ? texture(s.dictionary, s.name, s.width, s.height, was) : nullptr;
    void** const place = s.loaded ? place_of(s.dictionary, s.loaded) : nullptr;
    if (!place) {
        say("%s: the game made no texture for it (state %d; flags 0x%X, %u x %u, format %u, %u levels): nothing will show", name.c_str(), now, was[0], was[1], was[2], was[3], was[4]);
        return;
    }
    const std::vector<unsigned char> black(screen_bytes(s.width, s.height));
    void* const ours = make_texture(s.width, s.height, kFlat, black.data());
    if (const char* const wrong = ours ? fill(ours, black.data(), s.width, s.height, -1, 0) : "the game made none") {
        say("%s: no texture to write into: %s: nothing will show", name.c_str(), wrong);
        if (ours)
            drop_texture(ours);
        return;
    }
    *place = s.texture = ours;
    s.now = Screen::live;
    say("%s: texture ready", name.c_str());
}

void take_newest(const char* name, Screen& s)
{
    int x = -1, y = -1;
    input_screen_cursor(s.id, x, y);
    std::uint32_t latest = s.block->latest;
    if (!latest || (latest == s.shown && x == s.cursor_x && y == s.cursor_y))
        return;
    do {
        latest = s.block->latest;
        s.block->held = (latest & 3) + 1;
    } while (s.block->latest != latest); // the browser may have moved on before it saw the hold
    const unsigned char* const picture = screen_picture(s.block, s.width, s.height, latest & 3);
    const char* wrong = fill(s.texture, picture, s.width, s.height, x, y);
    if (!wrong && s.light)
        wrong = fill(s.light, picture, s.width, s.height, x, y);
    s.block->held = 0;
    if (wrong) {
        say("%s: its texture could not be filled: %s", name, wrong);
        s.now = Screen::broken;
        return;
    }
    if (!s.shown)
        say("%s: first picture", name);
    s.shown = latest;
    s.cursor_x = x;
    s.cursor_y = y;
}

bool draw(const Screen& s, const Area& area, int light = 255)
{
    if (!s.shown)
        return false;
    call(at::sprite, s.dictionary, s.name, area.x + area.w / 2, area.y + area.h / 2, area.w, area.h, 0.0f, light, light, light, 255, 0.0f, 0.0f, 1.0f, 1.0f);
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
    s->png = black_picture(width, height);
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
    drop_old();
    if (s->now == Screen::asked)
        prepare(name, *s);
    if (s->now != Screen::live)
        return;
    const char* wrong = nullptr;
    const bool lit = std::ranges::any_of(s->puts, &Put::lit);
    if (lit)
        g_day = day_at(static_cast<int>(call(at::clock_hours)), static_cast<int>(call(at::clock_minutes)));
    if (lit && !s->light) {
        const std::vector<unsigned char> black(screen_bytes(s->width, s->height));
        s->light = make_texture(s->width, s->height, kLight, black.data());
        s->cursor_x = -2; // so that it gets the picture there is
        if (!s->light)
            wrong = "the game made no texture for it";
    }
    take_newest(name, *s);
    for (const Put& p : s->puts)
        if (const char* const now = p.lit && s->light ? dress(p, s->light) : nullptr)
            wrong = now;
    if (wrong && wrong != s->wrong)
        say("%s: a lit panel cannot show it: %s", name, wrong);
    s->wrong = wrong;
    if (!s->shown || s->targets.empty())
        return;
    const int before = *reinterpret_cast<const int*>(g_base + at::render_id);
    for (const Target& t : s->targets) {
        call(at::draw_on, t.id);
        draw(*s, t.area, kOnProps);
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
    const std::uint64_t model = call(at::model, put.entity.a, put.entity.b);
    for (const auto& [_, other] : g_screens) // it shows one page at a time; the new one takes the place of the old
        std::erase_if(other->puts, [&](const Put& p) { return p.entity == put.entity; });
    put.theirs = panel_of(put.entity);
    if (put.theirs || std::ranges::find(kLit, model) != std::end(kLit)) {
        put.lit = true;
        s->puts.push_back(put);
        return 2;
    }
    if (area) {
        put.area = {area[0], area[1], area[2], area[3]};
    } else {
        for (const auto& [known, part] : kAreas)
            if (known == model)
                put.area = part;
    }
    auto target = std::find_if(s->targets.begin(), s->targets.end(), [&](const Target& t) { return t.area == put.area; });
    if (target == s->targets.end()) {
        // A part's target is larger by as much, so that the page keeps its size on it.
        const Target made = new_target(put.area, static_cast<int>(s->width / std::max(put.area.w, 0.1f)), static_cast<int>(s->height / std::max(put.area.h, 0.1f)));
        if (made.id == -1) {
            say("%s: the game has no render target left", name);
            return 0;
        }
        say("%s: render target %d%s", name, made.id, made.slot < 0 ? ", which every other script's is too: no slot of its own was free" : "");
        target = s->targets.insert(s->targets.end(), made);
    }
    for (int part = 0; part < 4; ++part) // which of its parts a model shows is not told; the others are ignored
        call(at::bind, put.entity.a, put.entity.b, part, target->id);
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
               take_off(p);
               return true;
           }) != 0;
}

EXPORT int __cdecl x3cef_screen_fit(const void* entity, float* out)
{
    Entity one;
    float values[6];
    if (!screens_start() || !entity || !out)
        return 0;
    std::memcpy(&one, entity, sizeof one);
    if (!fit(one, values))
        return 0;
    std::memcpy(out, values, sizeof values);
    return 1;
}

EXPORT int __cdecl x3cef_screens_near(const float* at, float radius, void* entities, int most)
{
    if (!screens_start() || !at || !entities || most <= 0)
        return 0;
    Near all[256];
    const int found = props_near(at, radius, all, static_cast<int>(std::size(all)));
    std::sort(all, all + found, [](const Near& a, const Near& b) { return a.away < b.away; });
    int count = 0;
    for (int i = 0; i < found && count < most; ++i)
        if (const Entity one = name_of(all[i].prop); one != Entity{})
            std::memcpy(static_cast<Entity*>(entities) + count++, &one, sizeof one);
    return count;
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
