// Research, not part of x3CEF: a live page on televisions in the world. Build 1.0.2.1 with x3CEF, x3Console, and
// ViceHook, whose script thread and object spawning it borrows.
//
// In x3Console: x3cef_screentest       a row of televisions in front of the player, each with the page
//               x3cef_screentest 2     the same with the other models
//               x3cef_screentest https://strp.games   a web site on them (the first row, if there is none yet)
//               x3cef_screentest turn  the row faces the other way
//               x3cef_screentest glow 100   one of the game's own glowing panels over each, with the page on it: how bright
//               x3cef_screentest light 150 4   a lamp in front of each instead: how strong, how far (0: none)
//               x3cef_screentest off   takes the page away (the televisions stay)
// In front of one, E moves the camera to it and gives its page the keyboard and the mouse, until Esc.
// Each step goes to x3cef-screentest.log before it is made.
#include "x3cef.h"
#include "x3console.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kBuild = 1794606036; // 1.0.2.1

namespace native {
constexpr std::uint64_t player_ped = 0x6471F11FF69D8A77, coords = 0x6C660BB25792A0F9, heading = 0x91D0AAF83DCF226A, forward = 0xA44F6468DBED263F,
                        set_heading = 0xBA3B9AE430D463F9, freeze = 0x294E68AB82610485, request_model = 0x9DB903CF05D701C5, model_loaded = 0x622A2E49ED7C4747,
                        screens_of_model = 0xBB2B5BD41887D70D, size_of_model = 0x2FAB58182347222A, beside = 0x4F1ED7B7E7660CD7, set_visible = 0x37B27ED0E86B4B03,
                        make_camera = 0x15B993B9A8320786, drop_camera = 0x2802AEBAB1981F49, camera_on = 0x9EC7FF3778D6A435, use_cameras = 0x1B6BD1B0CCD7EE98, camera_at = 0x611B6219061182BE,
                        camera_turn = 0xF52878E69C20597E, camera_angle = 0x77262BD6D89991A6, view_at = 0xF467A691A6ACDFDF, view_turn = 0xA7D6A859FDAD2D4A, view_angle = 0x311391AF095691A5, light = 0xF206D80B2D261FB3, rotate = 0x0121BBE16337CEB2, scale = 0xCC3E4B57B7CE42AB;
constexpr std::uint64_t all[] = {player_ped, coords, heading, forward, set_heading, freeze, request_model, model_loaded, screens_of_model, size_of_model, beside, set_visible,
                                 make_camera, drop_camera, camera_on, use_cameras, camera_at, camera_turn, camera_angle, view_at, view_turn, view_angle, light, rotate, scale};
constexpr std::uint32_t scripted_camera = 0x19286A9; // joaat("default_scripted_camera")
constexpr float pi = 3.14159265f; // headings and the camera's angles are radians in this game
}

struct Vector {
    float x = 0, y = 0, z = 0, w = 0;
};
struct Entity {
    std::uint64_t a = 0, b = 0;
};

// The low half of MurmurHash3 x64 128 (seed 0): the game's 64-bit name of models and texture dictionaries.
constexpr std::uint64_t name64(const char* text)
{
    std::uint64_t length = 0;
    while (text[length])
        ++length;
    constexpr std::uint64_t c1 = 0x87c37b91114253d5, c2 = 0x4cf5ad432745937f;
    std::uint64_t h1 = 0, h2 = 0;
    auto word = [&](std::uint64_t at, std::uint64_t count) {
        std::uint64_t k = 0;
        for (std::uint64_t i = 0; i < count; ++i)
            k |= static_cast<std::uint64_t>(static_cast<unsigned char>(text[at + i])) << (8 * i);
        return k;
    };
    auto first = [&](std::uint64_t k) { return std::rotl(k * c1, 31) * c2; };
    auto second = [&](std::uint64_t k) { return std::rotl(k * c2, 33) * c1; };
    std::uint64_t at = 0;
    for (; at + 16 <= length; at += 16) {
        h1 = (std::rotl(h1 ^ first(word(at, 8)), 27) + h2) * 5 + 0x52dce729;
        h2 = (std::rotl(h2 ^ second(word(at + 8, 8)), 31) + h1) * 5 + 0x38495ab5;
    }
    const std::uint64_t rest = length - at;
    if (rest > 8)
        h2 ^= second(word(at + 8, rest - 8));
    if (rest)
        h1 ^= first(word(at, rest < 8 ? rest : 8));
    h1 ^= length, h2 ^= length;
    h1 += h2, h2 += h1;
    auto mix = [](std::uint64_t k) {
        k = (k ^ k >> 33) * 0xff51afd7ed558ccd;
        k = (k ^ k >> 33) * 0xc4ceb9fe1a85ec53;
        return k ^ k >> 33;
    };
    return mix(h1) + mix(h2);
}
static_assert(name64("prop_am_tv_01a") == 0x7B6178E02AEE5083); // 14 letters
static_assert(name64("le_screen_tv_16x9_02a") == 0xD0DA91E7FD8CD114); // 21

const char kName[] = "screentest", kHint[] = "screentest-hint";
const std::vector<const char*> kRows[] = {
    {"prop_am_tv_01a", "prop_am_tv_02a", "prop_am_tv_02b", "prop_am_tv_03a", "prop_am_tv_03b", "prop_am_tv_04b"},
    {"prop_am_tv_05a", "prop_am_tv_07a", "prop_am_tv_08b", "prop_am_tv_10a", "prop_am_tv_11a", "prop_am_monitor_crt_01a", "prop_am_monitor_lcd_01a", "prop_am_monitor_lcd_01d",
     "prop_am_monitor_lcd_01g"}};

HMODULE g_self = nullptr;
std::wstring g_folder;
std::FILE* g_log = nullptr;

void say(const char* format, ...)
{
    if (!g_log)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list arguments;
    va_start(arguments, format);
    std::vfprintf(g_log, format, arguments);
    va_end(arguments);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

// ViceHook, looked up in the running game: nothing to link.
void (*vh_register)(HMODULE, void (*)()) = nullptr;
void (*vh_wait)(DWORD) = nullptr;
void (*vh_init)(std::uint64_t) = nullptr;
void (*vh_push)(std::uint64_t) = nullptr;
std::uint64_t* (*vh_call)() = nullptr;
BOOL (*vh_exists)(std::uint64_t) = nullptr;
BOOL (*vh_spawn)(std::uint64_t, Vector, Entity*) = nullptr;
std::uint32_t (*vh_version)() = nullptr;

template <class T> std::uint64_t cell(T value)
{
    std::uint64_t out = 0;
    std::memcpy(&out, &value, sizeof value);
    return out;
}
struct Call {
    std::uint64_t cells[16]{};
    int count = 0;
    template <class T> void add(T value)
    {
        if constexpr (sizeof(T) == 16) {
            std::memcpy(cells + count, &value, 16);
            count += 2;
        } else {
            cells[count++] = cell(value);
        }
    }
};
template <class R = std::uint64_t, class... A> R call(std::uint64_t id, A... arguments)
{
    Call c;
    (c.add(arguments), ...);
    vh_init(id);
    for (int i = 0; i < c.count; ++i)
        vh_push(c.cells[i]);
    R out{};
    if (const std::uint64_t* result = vh_call())
        std::memcpy(&out, result, sizeof out);
    return out;
}

struct Television {
    Entity entity;
    Vector low, high; // its model's corners
};
std::vector<Television> g_row;
float g_facing = 0;

// A television's material gives off no light of its own: after dark its page is as dark as the wall behind it. This is
// a stand-in: a lamp in front of each, which lights the page. It leaves a white spot on the glass.
float g_strength = 0, g_reach = 4;
void light_row()
{
    if (g_strength <= 0)
        return;
    for (const Television& tv : g_row) {
        const Vector at = call<Vector>(native::beside, tv.entity, Vector{(tv.low.x + tv.high.x) / 2, tv.low.y - 0.7f, (tv.low.z + tv.high.z) / 2, 0});
        call(native::light, at, 255, 255, 255, g_reach, g_strength);
    }
}

// The real thing, being tried: the game's own lit screens are panels of their own (le_screen_*), whose material does
// give off light. This puts the page in place of the picture on one. Addresses are for build 1.0.2.1.
namespace glow {
constexpr const char* model = "le_screen_blank_16x9";
constexpr std::uint32_t image_size = 0xB06D000, props = 0xABBE7C0 + 32, lookup = 0x3C2B660, set_texture = 0x4F66840, set_number = 0x4F96890, keep = 0xE9BE0;
constexpr std::uint32_t brightness = 0x5EEBED48, picture = 0xC8E8C282, lit_picture = 0xAD65ABA5; // names of the material's settings
constexpr std::uint64_t counted = 1ull << 63;                                                    // in a texture's place: a reference, not an address

std::uint64_t g_base = 0;
struct Changed {
    std::uint64_t shader;
    std::uint16_t place;
    std::uint64_t before;
};
std::vector<Changed> g_changed;
struct Light {
    std::uint64_t shader;
    unsigned char setting; // counted from 1
    float before;
};
std::vector<Light> g_lights;
std::vector<Entity> g_panels;

template <class T> T at(std::uint64_t address) // 0 where there is no memory
{
    T out{};
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), &out, sizeof out, &got) && got == sizeof out ? out : T{};
}
std::uint64_t pointer(std::uint64_t address) { return at<std::uint64_t>(address); }

bool set(std::uint64_t shader, std::uint16_t place, std::uint64_t texture, std::uint64_t reference)
{
    __try {
        reinterpret_cast<void (*)(std::uint64_t, std::uint16_t, unsigned char, std::uint64_t, std::uint64_t)>(g_base + set_texture)(shader, place, 0, texture, reference);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool shine(const Light& light, float strength)
{
    __try {
        alignas(16) const float value[4]{strength};
        reinterpret_cast<void (*)(std::uint64_t, unsigned char, const float*, std::uint64_t)>(g_base + set_number)(light.shader, light.setting, value, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool hold(std::uint64_t reference)
{
    __try {
        reinterpret_cast<void (*)(std::uint64_t, int)>(g_base + keep)(reference, 32);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::uint64_t find_texture(std::uint64_t dictionary, std::uint32_t name)
{
    __try {
        return reinterpret_cast<std::uint64_t (*)(std::uint64_t, std::uint32_t)>(g_base + lookup)(dictionary, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool find_game()
{
    if (wchar_t test[32]; GetEnvironmentVariableW(L"X3CEF_TEST_GAME", test, 32)) // a stand-in for its image
        g_base = std::wcstoull(test, nullptr, 16);
    HMODULE modules[1024];
    DWORD bytes = 0;
    if (!g_base && EnumProcessModules(GetCurrentProcess(), modules, sizeof modules, &bytes))
        for (DWORD i = 0; i < std::min<DWORD>(1024, bytes / sizeof(HMODULE)); ++i) {
            const auto from = reinterpret_cast<std::uint64_t>(modules[i]), headers = from + at<std::uint32_t>(from + 0x3C);
            if (at<std::uint32_t>(headers + 8) == kBuild && at<std::uint32_t>(headers + 0x50) == image_size)
                g_base = from;
        }
    return g_base != 0;
}

// Puts back what was there. Before the page's texture goes, or the panel would show one that is no more.
void undo()
{
    for (const Changed& c : g_changed)
        say("glow: place %u put back: %d", c.place, set(c.shader, c.place, pointer(pointer(c.shader + 0x10) + 8 * c.place), c.before));
    for (const Light& light : g_lights)
        shine(light, light.before);
    for (const Entity& panel : g_panels)
        call(native::set_visible, panel, 0);
    if (!g_changed.empty())
        vh_wait(200);
    g_changed.clear();
    g_lights.clear();
    g_panels.clear();
}

// The texture of the screen x3CEF made last: it calls them x3cef_1, x3cef_2 and so on. One that is ready has a resource.
std::uint64_t newest_texture()
{
    for (int screen = 64; screen; --screen) {
        const std::string own = "x3cef_" + std::to_string(screen);
        std::uint32_t name = 0;
        for (const char c : own)
            name += static_cast<unsigned char>(c), name += name << 10, name ^= name >> 6;
        name += name << 3, name ^= name >> 11, name += name << 15;
        if (const std::uint64_t texture = find_texture(name64(own.c_str()), name); texture && pointer(texture + 0x20))
            return texture;
    }
    return 0;
}

// The materials of the first prop of that model.
std::uint64_t materials()
{
    const std::uint64_t pool = pointer(g_base + props), size = at<std::uint32_t>(pool + 8), first = pointer(pool), key = name64(model);
    for (std::uint64_t i = 0; size && i < 60000; ++i) {
        const std::uint64_t prop = first + i * size, kind = pointer(prop + 0x20);
        if (kind && pointer(kind + 0x60) == key)
            return pointer(pointer(pointer(prop + 0x28) + 8) + 0x10);
    }
    return 0;
}

// A panel lies on its back, its picture to the sky: this stands it up in front of a television, as large as that.
bool place(const Television& tv, std::uint64_t key)
{
    alignas(16) Vector low, high;
    call(native::size_of_model, key, &low, &high);
    const Vector at = call<Vector>(native::beside, tv.entity, Vector{(tv.low.x + tv.high.x) / 2, tv.low.y - 0.02f, (tv.low.z + tv.high.z) / 2, 0});
    const float size = std::min((tv.high.x - tv.low.x) / (high.x - low.x), (tv.high.z - tv.low.z) / (high.y - low.y)) * 0.95f;
    Entity panel;
    if (!vh_spawn(key, at, &panel) || !(panel.a | panel.b))
        return false;
    g_panels.push_back(panel);
    call(native::freeze, panel, 1);
    call(native::rotate, panel, Vector{native::pi / 2, 0, call<float>(native::heading, tv.entity), 0}, 2, 1);
    say("glow: panel at %.2f %.2f %.2f, %.2f times its size", at.x, at.y, at.z, size);
    call(native::scale, panel, size);
    return true;
}

std::string put(float strength)
{
    if (!g_lights.empty()) { // there already
        for (const Light& light : g_lights)
            shine(light, strength);
        return "glow: strength " + std::to_string(static_cast<int>(strength));
    }
    undo();
    if (!find_game())
        return "glow: the game was not found in memory";
    const std::uint64_t key = name64(model);
    call(native::request_model, key, 0);
    for (int i = 0; i < 240 && !(call(native::model_loaded, key) & 0xFF); ++i)
        vh_wait(0);
    for (const Television& tv : g_row)
        if (!place(tv, key))
            return "glow: a panel could not be placed";
    std::uint64_t texture = 0, group = 0;
    for (int i = 0; i < 300 && !(group && texture); ++i) {
        x3cef_poll(kName);
        vh_wait(0);
        texture = newest_texture();
        group = materials();
    }
    const std::uint64_t view = pointer(texture + 0x28); // what a material holds: it names the texture at +8, and where the card finds it at +18
    say("glow: texture %llX, view %llX (+8 %llX, +18 %llX), materials %llX", texture, view, pointer(view + 8), pointer(view + 0x18), group);
    if (!group || !texture || pointer(view + 8) != texture || !pointer(view + 0x18))
        return "glow: the panels are there, but their picture could not be changed";
    const std::uint64_t list = pointer(group + 0x10);
    for (unsigned i = 0; i < std::min<unsigned>(at<std::uint16_t>(group + 0x18), 16); ++i) {
        const std::uint64_t shader = pointer(list + 8 * i), effect = pointer(shader), kind = pointer(effect), settings = pointer(kind + 0x50), layout = pointer(effect + 0xC88);
        bool lit = false;
        std::vector<std::uint16_t> places;
        for (unsigned n = 0; n < at<unsigned char>(kind + 4); ++n) {
            const std::uint64_t setting = settings + 16 * n;
            const auto id = at<std::uint32_t>(setting);
            const auto place = at<std::uint16_t>(setting + 8);
            if (id == brightness) {
                lit = true;
                const std::uint64_t row = layout + (at<std::uint16_t>(layout) + at<std::uint16_t>(setting + 10)) * 24ull;
                g_lights.push_back({shader, static_cast<unsigned char>(n + 1), at<float>(pointer(pointer(shader + 8) + 8 * place) + at<std::uint16_t>(row + 12))});
                say("glow: material %u gives off light: %.1f; set to %.1f: %d", i, g_lights.back().before, strength, shine(g_lights.back(), strength));
            }
            if ((id == picture || id == lit_picture) && !at<unsigned char>(setting + 12))
                places.push_back(place);
        }
        say("glow: material %u, kind %llX: %s, %zu pictures", i, kind - g_base, lit ? "lit" : "not lit", places.size());
        for (const std::uint16_t place : lit ? places : std::vector<std::uint16_t>{}) {
            const std::uint64_t before = pointer(pointer(shader + 0x10) + 8 * place);
            if (!(before & counted) || !hold(before & ~counted)) {
                say("glow: place %u holds %llX: left alone", place, before);
                continue;
            }
            say("glow: place %u, was %llX", place, before);
            g_changed.push_back({shader, place, before & ~counted});
            say("glow: changed: %d", set(shader, place, view, 0));
        }
    }
    return g_changed.empty() ? "glow: the panels have no lit picture to change" : "glow: the page is on the panels, strength " + std::to_string(static_cast<int>(strength));
}
} // namespace glow

// The camera's way to a television and back.
struct View {
    int camera = -1;
    bool leaving = false;
    ULONGLONG since = 0;
    Vector at, turn; // in front of the television
    float angle = 50;
} g_view;

void hint(const char* text)
{
    static std::string told;
    if (told != text)
        x3cef_send(kHint, ("{\"text\":\"" + (told = text) + "\"}").c_str());
}

void close_view()
{
    if (g_view.camera < 0)
        return;
    say("camera %d put away", g_view.camera);
    call(native::use_cameras, 0, 0, 0, 1, 0, 0);
    call(native::camera_on, g_view.camera, 0);
    call(native::drop_camera, g_view.camera, 0);
    call(native::set_visible, call<Entity>(native::player_ped), 1);
    x3cef_focus(kName, 0, 0);
    g_view = {};
}

void open_view(const Television& tv)
{
    const Vector &low = tv.low, &high = tv.high;
    RECT window{0, 0, 16, 9};
    GetClientRect(GetForegroundWindow(), &window);
    const float aspect = window.bottom ? static_cast<float>(window.right) / static_cast<float>(window.bottom) : 1.78f;
    const float half = std::max((high.z - low.z) / 2, (high.x - low.x) / 2 / aspect);
    const float away = half * 1.1f / std::tan(g_view.angle / 2 * native::pi / 180);
    g_view.at = call<Vector>(native::beside, tv.entity, Vector{(low.x + high.x) / 2, low.y - away, (low.z + high.z) / 2, 0});
    g_view.turn = {0, 0, call<float>(native::heading, tv.entity), 0};
    say("television %.2f x %.2f, camera %.2f m from it, at %.2f %.2f %.2f, turned %.2f", high.x - low.x, high.z - low.z, away, g_view.at.x, g_view.at.y, g_view.at.z, g_view.turn.z);
    g_view.camera = call<int>(native::make_camera, native::scripted_camera, 0);
    if (g_view.camera < 0) {
        say("the game made no camera");
        return;
    }
    say("camera %d; page focused: %d", g_view.camera, x3cef_focus(kName, 1, 1));
    g_view.since = GetTickCount64();
    call(native::set_visible, call<Entity>(native::player_ped), 0); // or the player stands in the way
}

void move_view()
{
    if (!g_view.leaving && !x3cef_focused(kName)) { // Esc
        g_view.leaving = true;
        g_view.since = GetTickCount64();
    }
    float t = std::min(1.f, static_cast<float>(GetTickCount64() - g_view.since) / 600);
    if (g_view.leaving && t == 1)
        return close_view();
    t = t * t * (3 - 2 * t);
    if (g_view.leaving)
        t = 1 - t;
    const Vector from = call<Vector>(native::view_at), turn = call<Vector>(native::view_turn, 2);
    const float angle = call<float>(native::view_angle);
    auto mix = [t](float a, float b) { return a + (b - a) * t; };
    auto mix_turn = [t](float a, float b) { return a + std::remainder(b - a, 2 * native::pi) * t; };
    call(native::camera_at, g_view.camera, Vector{mix(from.x, g_view.at.x), mix(from.y, g_view.at.y), mix(from.z, g_view.at.z), 0}, 0);
    call(native::camera_turn, g_view.camera, Vector{mix_turn(turn.x, 0), mix_turn(turn.y, 0), mix_turn(turn.z, g_view.turn.z), 0}, 2, 0);
    call(native::camera_angle, g_view.camera, mix(angle > 1 ? angle : g_view.angle, g_view.angle));
    call(native::camera_on, g_view.camera, 1);
    call(native::use_cameras, 1, 0, 0, 1, 0, 0);
}

// The television the player stands at, if any.
const Television* near_one()
{
    const Vector at = call<Vector>(native::coords, call<Entity>(native::player_ped), 1);
    const Television* nearest = nullptr;
    float least = 2.2f;
    for (const Television& tv : g_row) {
        const Vector there = call<Vector>(native::coords, tv.entity, 1);
        if (const float distance = std::hypot(there.x - at.x, there.y - at.y); distance < least)
            least = distance, nearest = &tv;
    }
    return nearest;
}

void walk_up()
{
    static bool was = false;
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    const bool down = process == GetCurrentProcessId() && GetAsyncKeyState('E') < 0, pressed = down && !was;
    was = down;
    if (g_view.camera >= 0) {
        hint(g_view.leaving ? "" : "Esc  leave the screen");
        return move_view();
    }
    const Television* const tv = x3cef_focused(nullptr) ? nullptr : near_one();
    hint(tv ? "E  use this screen" : "");
    if (tv && pressed)
        open_view(*tv);
}

void set_out_row(const std::vector<const char*>& models)
{
    g_row.clear();
    const Entity ped = call<Entity>(native::player_ped);
    const Vector at = call<Vector>(native::coords, ped, 1), ahead = call<Vector>(native::forward, ped);
    g_facing = call<float>(native::heading, ped);
    say("player at %.1f %.1f %.1f, facing %.2f", at.x, at.y, at.z, g_facing);
    for (const char* model : models)
        call(native::request_model, name64(model), 0);
    int patience = 240; // frames, for all of them together: a name that is no model never loads
    float place = -static_cast<float>(models.size() - 1) / 2;
    for (const char* model : models) {
        const std::uint64_t key = name64(model);
        bool there = false;
        for (; !(there = (call(native::model_loaded, key) & 0xFF) != 0) && patience > 0; --patience)
            vh_wait(0);
        say("%s: %s, screens %d", model, there ? "loaded" : "not loaded", there ? call<int>(native::screens_of_model, key) : 0);
        const float aside = place++ * 1.5f; // three metres ahead, a metre and a half apart
        Entity tv;
        if (!there || !vh_spawn(key, {at.x + ahead.x * 3 + ahead.y * aside, at.y + ahead.y * 3 - ahead.x * aside, at.z, 0}, &tv) || !(tv.a | tv.b)) {
            say("%s: could not be placed", model);
            continue;
        }
        call(native::freeze, tv, 1);
        call(native::set_heading, tv, g_facing); // props show their front to the south at 0, so to the player
        say("%s: page put on it: %d", model, x3cef_screen_put(kName, &tv, nullptr));
        alignas(16) Vector low, high;
        call(native::size_of_model, key, &low, &high);
        g_row.push_back({tv, low, high});
    }
}

std::mutex g_lock;
std::string g_asked; // by the console's thread, for the script's
void ask(const char* arguments, void*)
{
    std::lock_guard held(g_lock);
    g_asked = *arguments ? arguments : "1";
}

void answer(const std::string& text)
{
    say("%s", text.c_str());
    x3console_print("x3cef", text.c_str());
}

void script()
{
    bool good = vh_version() == kBuild, commands = false;
    say("ViceHook's script runs; game build %u", vh_version());
    for (const std::uint64_t id : native::all)
        good = good && vh_exists(id);
    if (!good)
        say("not the game this was written for: it does nothing");
    bool screen = false;
    for (int frames = 0; good; vh_wait(0)) {
        if (!commands && (commands = x3console_register("x3cef_screentest", "[1|2|https://...|turn|light <strength> <reach>|glow <strength>|off]", "a live page on a row of televisions in front of you", &ask, nullptr) != 0))
            say("ready: x3cef_screentest in x3Console");
        std::string asked;
        {
            std::lock_guard held(g_lock);
            asked.swap(g_asked);
        }
        const bool site = asked.starts_with("https://") || asked.starts_with("http://");
        if (!asked.empty())
            close_view(), hint("");
        if (asked == "off") {
            hint("");
            glow::undo();
            g_row.clear();
            screen = false;
            answer(x3cef_remove(kName) ? "screen test off" : "no screen test is on");
        } else if (asked == "turn") {
            g_facing += native::pi;
            for (const Television& tv : g_row)
                call(native::set_heading, tv.entity, g_facing);
            answer("the row is turned");
        } else if (asked.starts_with("light")) {
            const int given = std::sscanf(asked.c_str(), "light %f %f", &g_strength, &g_reach);
            char text[80];
            std::snprintf(text, sizeof text, "lamps %s: strength %.0f, reach %.1f m", given > 0 ? "set" : "are", g_strength, g_reach);
            answer(text);
        } else if (asked.starts_with("glow")) {
            float strength = 100;
            std::sscanf(asked.c_str(), "glow %f", &strength);
            answer(screen ? glow::put(strength) : "put a page on the televisions first: x3cef_screentest https://...");
        } else if (site || asked == "1" || asked == "2") {
            answer(site ? asked + " on the televisions" : "screen test, row " + asked);
            frames = site ? -1 : 0;
            x3cef_page(kHint, "x3cef-screentest-ui/hint.html", 0);
            glow::undo();
            screen = (site ? x3cef_screen(kName, asked.c_str(), 1280, 720, X3CEF_NETWORK) : x3cef_screen(kName, "x3cef-screentest-ui/index.html", 1024, 576, 0)) != 0;
            if (!screen)
                answer("x3CEF made no screen: x3cef.log says why");
            else if (!site || g_row.empty())
                set_out_row(kRows[asked == "2"]);
            else
                for (const Television& tv : g_row)
                    x3cef_screen_put(kName, &tv.entity, nullptr);
        } else if (!asked.empty()) {
            answer("x3cef_screentest, then 1, 2, an address (https://...), turn, light, glow or off");
        }
        x3cef_poll(kName);
        x3cef_poll(kHint);
        if (!g_row.empty())
            light_row(), walk_up();
        if (frames >= 0 && ++frames % 30 == 0) // a web site is not told
            x3cef_send(kName, ("{\"frames\":" + std::to_string(frames) + "}").c_str());
    }
}

DWORD WINAPI start(void*)
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    g_folder = std::wstring(path).substr(0, std::wstring(path).find_last_of(L'\\') + 1);
    g_log = _wfopen((g_folder + L"x3cef-screentest.log").c_str(), L"w");
    HMODULE vice = nullptr;
    for (int i = 0; i < 2400 && !(vice = GetModuleHandleW(L"ViceHook.dll")); ++i) // two minutes
        Sleep(50);
    auto find = [&](auto& to, const char* name) {
        to = vice ? std::bit_cast<std::remove_reference_t<decltype(to)>>(GetProcAddress(vice, name)) : nullptr;
        if (vice && !to)
            say("ViceHook has no %s", name);
        return to != nullptr;
    };
    const bool all = find(vh_register, "scriptRegister") & find(vh_wait, "scriptWait") & find(vh_init, "nativeInit") & find(vh_push, "nativePush64") &
                     find(vh_call, "nativeCall") & find(vh_exists, "nativeExists") & find(vh_spawn, "spawnObject") & find(vh_version, "getGameVersion");
    if (all)
        vh_register(g_self, &script);
    else
        say("ViceHook.dll %s: this does nothing", vice ? "is another version" : "was not loaded");
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = self;
        DisableThreadLibraryCalls(self);
        if (HANDLE thread = CreateThread(nullptr, 0, &start, nullptr, 0, nullptr))
            CloseHandle(thread);
    }
    return TRUE;
}
