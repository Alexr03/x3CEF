// Pages on screens in the world: the game's side. Each has a texture made by the game, into which the browser's newest
// picture is copied, and draws it onto the props it was put on. The rest of x3CEF needs nothing of the game's; this
// calls its functions at fixed addresses, so on another build it is off and says so. How each was found: docs/dui.md.
// Everything that touches the game runs inside the mod's x3cef_poll, x3cef_screen_put and so on, on its tick.
#include "x3cef.hpp"

#include <psapi.h>

#include <algorithm>
#include <array>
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
constexpr std::uint32_t allocate = 0x3C052D0, deallocate = 0x3C06EF0, bind = 0x3C17F90, draw_on = 0x44C3F40, sprite = 0x3C07B10, model = 0x3C0A460;
constexpr std::uint32_t natives_lock = 0xAAD44E0, leave_lock = 0x4D9DAB0;
constexpr std::uint32_t targets_lock = 0x7663CC0, enter_lock = 0x4B40, only_slot = 0x765F6A8, next_slot = 0x765F6AA; // render targets
constexpr std::uint32_t render_id = 0x9E24988;                                                           // what draw_on set last
constexpr std::uint32_t loader = 0x78D5450, request = 0x274DD60, ready = 0x274E030, failed = 0x274E0A0, release = 0x274D7F0; // pictures in memory
constexpr std::uint32_t lookup = 0x3C2B660, make = 0x5204E60, drop = 0x4FB0380, lock = 0x5121690, unlock = 0x4E8ABE0; // textures
constexpr std::uint32_t buckets = 0xAB42F18, bucket_count = 0xAB42F20, nodes = 0xAB42F08, dictionaries = 0xAB42E88, dictionary_at = 0x3B530; // where they are found by name
constexpr std::uint32_t prop_of = 0x350170, own_materials = 0x953A00, find_own = 0x5094FA0, drop_own = 0x5238060; // a prop's materials, and a copy for it alone
constexpr std::uint32_t set_texture = 0x4F66840, set_number = 0x4F96890, screen_record = 0x659D580;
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
void* make_texture(int width, int height, const void* pixels)
{
    struct {
        std::uint16_t width, height, depth;
        unsigned char kind, format, tiling, samples, levels, rest[5];
    } const what{static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(height), 1, 1, 28, 0, 0, 1, {}}; // 28: red, green, blue, alpha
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

// Panels: props whose material gives off light, as the game's own lit screens (le_screen_*) do. Such a prop is given
// materials of its own, by the function the game does it with, and the page in place of their picture. The copy is lost
// when the game drops and remakes what it draws of the prop, so this looks again on each tick.
struct Panel {
    Entity entity;
    float strength;
};
template <class T>
T& in(const void* from, std::size_t offset)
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

// Null, or what is wrong with it.
const char* dress(const Panel& panel, void* texture)
{
    constexpr std::uint32_t brightness = 0x5EEBED48, picture = 0xC8E8C282, lit_picture = 0xAD65ABA5; // the settings' names
    __try {
        const Bytes view = in<Bytes>(texture, 0x28), prop = prop_of(panel.entity), drawn = prop ? in<Bytes>(prop, 0x28) : nullptr;
        if (!drawn)
            return nullptr; // gone, or not there to be drawn yet
        if (!view || in<void*>(view, 8) != texture)
            return "the page's texture is not as expected";
        const Bytes own = reinterpret_cast<Bytes (*)(Bytes)>(g_base + (has_own(drawn) ? at::find_own : at::own_materials))(drawn);
        if (!own)
            return "the game gave it no materials of its own";
        bool lit = false;
        for (int i = 0; i < in<std::uint16_t>(own, 0x18); ++i) {
            const Bytes material = in<Bytes*>(own, 0x10)[i], effect = in<Bytes>(material, 0), kind = in<Bytes>(effect, 0), layout = in<Bytes>(effect, 0xC88);
            const int count = kind[4];
            const auto setting = [&](int n) { return in<Bytes>(kind, 0x50) + 16 * n; };
            int light = 0;
            while (light < count && in<std::uint32_t>(setting(light), 0) != brightness)
                ++light;
            if (light == count)
                continue;
            lit = true;
            const Bytes row = layout + (in<std::uint16_t>(layout, 0) + in<std::uint16_t>(setting(light), 10)) * 24;
            if (in<float>(in<Bytes*>(material, 8)[in<std::uint16_t>(setting(light), 8)], in<std::uint16_t>(row, 12)) != panel.strength) {
                alignas(16) const float value[4]{panel.strength};
                reinterpret_cast<void (*)(Bytes, unsigned char, const float*, std::uint64_t)>(g_base + at::set_number)(material, static_cast<unsigned char>(light + 1), value, 4);
            }
            for (int n = 0; n < count; ++n) {
                const std::uint32_t name = in<std::uint32_t>(setting(n), 0);
                const std::uint16_t place = in<std::uint16_t>(setting(n), 8);
                if ((name == picture || name == lit_picture) && !setting(n)[12] && in<Bytes*>(material, 0x10)[place] != view)
                    reinterpret_cast<void (*)(Bytes, std::uint16_t, unsigned char, Bytes, void*)>(g_base + at::set_texture)(material, place, 0, view, nullptr);
            }
        }
        return lit ? nullptr : "none of its materials gives off light";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "the game faulted";
    }
}
void undress(const Panel& panel) // it looks as every other of its model again
{
    __try {
        const Bytes prop = prop_of(panel.entity), drawn = prop ? in<Bytes>(prop, 0x28) : nullptr;
        if (drawn && has_own(drawn))
            reinterpret_cast<void (*)(Bytes)>(g_base + at::drop_own)(drawn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The glass of a television, from its model: the middle of its front, its tilt, width and height.
bool fit(const Entity& entity, float (&out)[6])
{
    __try {
        const Bytes prop = prop_of(entity), drawn = prop ? in<Bytes>(prop, 0x28) : nullptr;
        if (!drawn)
            return false;
        int material = -1; // the record names those that take a picture, the screen's first
        for (Bytes node = in<Bytes>(in<Bytes>(prop, 0x20), 0x10); node && material < 0; node = in<Bytes>(node, 8))
            if (const Bytes record = in<Bytes>(node, 0); in<std::uintptr_t>(record, 0) == g_base + at::screen_record)
                for (int i = 0; i < 8 && material < 0; ++i)
                    if (record[0x18 + 16 * i + 2])
                        material = record[0x18 + 16 * i];
        const Bytes mesh = **in<Bytes**>(in<Bytes>(drawn, 8), 0x50);
        const int count = in<std::uint16_t>(mesh, 0x10);
        for (int i = 0; material >= 0 && i < count; ++i) {
            if (in<std::uint16_t*>(mesh, 0x20)[i] != material)
                continue;
            const float* const box = in<float*>(mesh, 0x18) + 8 * (i + (count > 1)), *const low = box, *const high = box + 4; // the first is all of it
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
    enum { asked, live, broken } now = asked;
    std::uint32_t shown = 0;
    int cursor_x = -1, cursor_y = -1; // as drawn
    std::vector<Target> targets;
    std::vector<Put> puts;
    std::vector<Panel> panels;
    const char* wrong = nullptr; // with a panel, as last said

    ~Screen()
    {
        for (const Panel& p : panels)
            undress(p);
        for (const Put& p : puts)
            for (int part = 0; part < 4; ++part)
                call(at::bind, p.entity.a, p.entity.b, part, -1);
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
    void* const ours = make_texture(s.width, s.height, black.data());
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
    const char* const wrong = fill(s.texture, screen_picture(s.block, s.width, s.height, latest & 3), s.width, s.height, x, y);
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
    take_newest(name, *s);
    if (!s->shown)
        return;
    const char* wrong = nullptr;
    for (const Panel& p : s->panels)
        if (const char* const now = dress(p, s->texture))
            wrong = now;
    if (wrong != s->wrong && wrong)
        say("%s: a panel cannot show it: %s", name, wrong);
    s->wrong = wrong;
    if (s->targets.empty())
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
    const auto panels = std::erase_if(s->panels, [&](const Panel& p) {
        if (entity && p.entity != one)
            return false;
        undress(p);
        return true;
    });
    return std::erase_if(s->puts, [&](const Put& p) {
               if (entity && p.entity != one)
                   return false;
               for (int part = 0; part < 4; ++part)
                   call(at::bind, p.entity.a, p.entity.b, part, -1);
               return true;
           }) + panels != 0;
}

EXPORT int __cdecl x3cef_screen_panel(const char* name, const void* entity, float strength)
{
    std::lock_guard held(g_screens_lock);
    Screen* const s = find(name);
    Panel panel{{}, strength};
    if (!s || !entity || !(strength >= 0))
        return 0;
    std::memcpy(&panel.entity, entity, sizeof panel.entity);
    if (panel.entity == Entity{})
        return 0;
    for (const auto& [_, other] : g_screens) // it shows one page at a time
        std::erase_if(other->panels, [&](const Panel& p) { return p.entity == panel.entity; });
    s->panels.push_back(panel);
    return 1;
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
