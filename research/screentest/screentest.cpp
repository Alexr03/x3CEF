// Research, not part of x3CEF: a live page on televisions in the world. Build 1.0.2.1 with x3CEF, x3Console, and
// ViceHook, whose script thread and object spawning it borrows.
//
// In x3Console: x3cef_screentest       a row of televisions in front of the player, each with a lit panel showing the page
//               x3cef_screentest 2     the same with the other models
//               x3cef_screentest https://strp.games https://example.com   web sites instead, one after the other along the row
//               x3cef_screentest turn  the row faces the other way
//               x3cef_screentest off   takes the pages away (the televisions stay)
// In front of one, E moves the camera to it and gives its page the keyboard and the mouse, until Esc.
// Each step goes to x3cef-screentest.log before it is made.
#include "x3cef.h"
#include "x3console.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <fstream>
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
                        camera_turn = 0xF52878E69C20597E, camera_angle = 0x77262BD6D89991A6, view_at = 0xF467A691A6ACDFDF, view_turn = 0xA7D6A859FDAD2D4A, view_angle = 0x311391AF095691A5, rotate = 0x0121BBE16337CEB2, scale = 0xCC3E4B57B7CE42AB, travel = 0xA12259A42077DD3A, set_clock = 0x04D21127C5AD3A60;
constexpr std::uint64_t all[] = {player_ped, coords, heading, forward, set_heading, freeze, request_model, model_loaded, screens_of_model, size_of_model, beside, set_visible,
                                 make_camera, drop_camera, camera_on, use_cameras, camera_at, camera_turn, camera_angle, view_at, view_turn, view_angle, rotate, scale, travel, set_clock};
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
    {"prop_am_tv_02b", "prop_am_tv_03b", "prop_am_tv_04b"}, // from a ceiling, as in the Rusty Anchor, and the largest
    {"prop_am_tv_05a", "prop_am_tv_07a", "prop_am_monitor_lcd_01a"}};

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
    Entity entity, panel;
    Vector low, high; // its model's corners
    Vector glass;     // the middle of its screen, in its own space
    float tilt = 0, width = 0, height = 0;
    std::string page; // the screen on it
    bool fitted = false;
};
std::vector<Television> g_row;
std::vector<std::string> g_pages; // the screens there are
float g_facing = 0;

// One of the game's own lit panels, stood up on a television's glass and as large as that. It lies on its back in its
// own space, its picture to the sky, a centimetre below its middle.
constexpr const char* kPanel = "le_screen_tv_16x9_02a";
void place_panel(Television& tv)
{
    const float size = 0.99f * std::min(tv.width / 0.532f, tv.height / 0.298f); // its picture's own size, and as much smaller than the glass as the game's own is
    const float out = 0.004f + 0.01f * size;                           // from the glass, along the way it faces
    const Vector at = call<Vector>(native::beside, tv.entity, Vector{tv.glass.x, tv.glass.y - out * std::cos(tv.tilt), tv.glass.z - out * std::sin(tv.tilt), 0});
    if (!vh_spawn(name64(kPanel), at, &tv.panel) || !(tv.panel.a | tv.panel.b)) {
        say("a panel could not be placed");
        return;
    }
    call(native::freeze, tv.panel, 1);
    call(native::rotate, tv.panel, Vector{native::pi / 2 + tv.tilt, 0, call<float>(native::heading, tv.entity), 0}, 2, 1);
    call(native::scale, tv.panel, size);
    say("panel at %.3f %.3f %.3f, leaning %.2f, %.3f times its size", at.x, at.y, at.z, tv.tilt, size);
}
bool stand_panel(Television& tv) // false until the game has what it draws of it, which it makes only once it is in view
{
    float fit[6];
    if (!x3cef_screen_fit(&tv.entity, fit))
        return false;
    tv.glass = {fit[0], fit[1], fit[2], 0}, tv.tilt = fit[3], tv.width = fit[4], tv.height = fit[5], tv.fitted = true;
    say("glass at %.3f %.3f %.3f, leaning %.2f, %.3f x %.3f", fit[0], fit[1], fit[2], fit[3], fit[4], fit[5]);
    place_panel(tv);
    return true;
}

void show_pages()
{
    for (std::size_t i = 0; i < g_row.size() && !g_pages.empty(); ++i) {
        Television& tv = g_row[i];
        tv.page = g_pages[i % g_pages.size()];
        const bool lit = tv.panel.a | tv.panel.b;
        const int put = x3cef_screen_put(tv.page.c_str(), lit ? &tv.panel : &tv.entity, nullptr);
        say("television %zu: %s on its %s: %d", i + 1, tv.page.c_str(), lit ? "panel" : "own screen", put);
    }
}

void add_panels() // to those that had none when the pages were put on
{
    for (Television& tv : g_row)
        if (!tv.fitted && stand_panel(tv)) {
            x3cef_screen_take(tv.page.c_str(), &tv.entity);
            say("its page on its panel: %d", x3cef_screen_put(tv.page.c_str(), &tv.panel, nullptr));
        }
}

void hide_panels()
{
    for (const Television& tv : g_row)
        if (tv.panel.a | tv.panel.b)
            call(native::set_visible, tv.panel, 0);
}

void drop_pages()
{
    for (const std::string& page : g_pages)
        x3cef_remove(page.c_str());
    g_pages.clear();
}

// The camera's way to a television and back.
struct View {
    int camera = -1;
    bool leaving = false;
    ULONGLONG since = 0;
    Vector at, turn; // in front of the television
    float angle = 50;
    std::string page;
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
    x3cef_focus(g_view.page.c_str(), 0, 0);
    g_view = {};
}

void open_view(const Television& tv)
{
    RECT window{0, 0, 16, 9};
    GetClientRect(GetForegroundWindow(), &window);
    const float aspect = window.bottom ? static_cast<float>(window.right) / static_cast<float>(window.bottom) : 1.78f;
    const float half = std::max(tv.height / 2, tv.width / 2 / aspect);
    const float away = half * 1.1f / std::tan(g_view.angle / 2 * native::pi / 180);
    g_view.at = call<Vector>(native::beside, tv.entity, Vector{tv.glass.x, tv.glass.y - away * std::cos(tv.tilt), tv.glass.z - away * std::sin(tv.tilt), 0});
    g_view.turn = {tv.tilt, 0, call<float>(native::heading, tv.entity), 0};
    g_view.page = tv.page;
    say("television %.2f x %.2f, camera %.2f m from it, at %.2f %.2f %.2f, turned %.2f", tv.width, tv.height, away, g_view.at.x, g_view.at.y, g_view.at.z, g_view.turn.z);
    g_view.camera = call<int>(native::make_camera, native::scripted_camera, 0);
    if (g_view.camera < 0) {
        say("the game made no camera");
        return;
    }
    say("camera %d; page focused: %d", g_view.camera, x3cef_focus(tv.page.c_str(), 1, 1));
    g_view.since = GetTickCount64();
    call(native::set_visible, call<Entity>(native::player_ped), 0); // or the player stands in the way
}

void move_view()
{
    if (!g_view.leaving && !x3cef_focused(g_view.page.c_str())) { // Esc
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
    call(native::camera_turn, g_view.camera, Vector{mix_turn(turn.x, g_view.turn.x), mix_turn(turn.y, 0), mix_turn(turn.z, g_view.turn.z), 0}, 2, 0);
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
    hide_panels();
    g_row.clear();
    const Entity ped = call<Entity>(native::player_ped);
    const Vector at = call<Vector>(native::coords, ped, 1), ahead = call<Vector>(native::forward, ped);
    g_facing = call<float>(native::heading, ped);
    say("player at %.1f %.1f %.1f, facing %.2f", at.x, at.y, at.z, g_facing);
    for (const char* model : models)
        call(native::request_model, name64(model), 0);
    call(native::request_model, name64(kPanel), 0);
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
        alignas(16) Vector low, high;
        call(native::size_of_model, key, &low, &high);
        g_row.push_back({tv, {}, low, high, {(low.x + high.x) / 2, low.y, (low.z + high.z) / 2, 0}, 0, high.x - low.x, high.z - low.z, {}});
    }
    while (!(call(native::model_loaded, name64(kPanel)) & 0xFF) && patience-- > 0)
        vh_wait(0);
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
    for (int frames = 0; good; vh_wait(0)) {
        if (!commands && (commands = x3console_register("x3cef_screentest", "[1|2|https://... https://...|turn|bar|theirs|off]", "live pages on a row of televisions in front of you", &ask, nullptr) != 0))
            say("ready: x3cef_screentest in x3Console");
        std::string asked;
        {
            std::lock_guard held(g_lock);
            asked.swap(g_asked);
        }
        if (const std::wstring order = g_folder + L"x3cef-screentest.txt"; asked.empty() && GetFileAttributesW(order.c_str()) != INVALID_FILE_ATTRIBUTES) { // a test without hands
            {
                std::ifstream file(order);
                std::getline(file, asked);
            }
            DeleteFileW(order.c_str());
        }
        const bool site = asked.starts_with("https://") || asked.starts_with("http://");
        if (!asked.empty())
            close_view(), hint("");
        if (asked == "off") {
            answer(g_pages.empty() ? "no screen test is on" : "screen test off");
            drop_pages();
            hide_panels();
            g_row.clear();
        } else if (asked == "bar") { // the Rusty Anchor at night, whose televisions are on
            call(native::set_clock, 23, 0, 0, 0);
            call(native::travel, 0, Vector{-2257.1f, -5272.5f, 3.9f, 0}, 3.57f, 1, 1, 1, 0, 0, 1);
            answer("to the Rusty Anchor, at 23:00");
        } else if (asked.starts_with("hour ")) {
            const int hour = std::clamp(std::atoi(asked.c_str() + 5), 0, 23);
            call(native::set_clock, hour, 0, 0, 0);
            answer("it is " + std::to_string(hour) + ":00");
        } else if (asked == "theirs" && !g_pages.empty()) { // the second page on the screens already there too, or off them again
            static std::vector<Entity> theirs;
            for (const Entity& panel : theirs)
                x3cef_screen_take(g_pages[g_pages.size() > 1].c_str(), &panel);
            const bool off = !theirs.empty();
            theirs.clear();
            const Vector at = call<Vector>(native::coords, call<Entity>(native::player_ped), 1);
            Entity near_ones[32];
            for (int i = 0, n = off ? 0 : x3cef_screens_near(&at.x, 25, near_ones, 32); i < n; ++i) {
                if (std::ranges::any_of(g_row, [&](const Television& tv) { return !std::memcmp(&tv.entity, &near_ones[i], sizeof(Entity)); }))
                    continue;
                const Vector there = call<Vector>(native::coords, near_ones[i], 1);
                say("a screen at %.2f %.2f %.2f: %d", there.x, there.y, there.z, x3cef_screen_put(g_pages[g_pages.size() > 1].c_str(), &near_ones[i], nullptr));
                theirs.push_back(near_ones[i]);
            }
            answer(off ? "off the game's own screens" : std::to_string(theirs.size()) + " of the game's own screens have the page");
        } else if (asked == "turn") {
            g_facing += native::pi;
            for (Television& tv : g_row) {
                call(native::set_heading, tv.entity, g_facing);
                if (tv.panel.a | tv.panel.b) { // another in its place
                    x3cef_screen_take(tv.page.c_str(), &tv.panel);
                    call(native::set_visible, tv.panel, 0);
                    tv.panel = {};
                    place_panel(tv);
                }
            }
            show_pages();
            answer("the row is turned");
        } else if (site || asked == "1" || asked == "2") {
            frames = site ? -1 : 0;
            x3cef_page(kHint, "x3cef-screentest-ui/hint.html", 0);
            drop_pages();
            std::istringstream words(site ? asked : "x3cef-screentest-ui/index.html");
            for (std::string page; g_pages.size() < 3 && words >> page;) {
                const std::string name = kName + std::to_string(g_pages.size() + 1);
                if (site ? x3cef_screen(name.c_str(), page.c_str(), 1280, 720, X3CEF_NETWORK) : x3cef_screen(name.c_str(), page.c_str(), 1024, 576, 0))
                    g_pages.push_back(name);
                else
                    answer("x3CEF made no screen for " + page + ": x3cef.log says why");
            }
            if (!site || g_row.empty())
                set_out_row(kRows[asked == "2"]);
            show_pages();
            answer(std::to_string(g_pages.size()) + (g_pages.size() == 1 ? " page on " : " pages on ") + std::to_string(g_row.size()) + " televisions");
        } else if (!asked.empty()) {
            answer("x3cef_screentest, then 1, 2, an address (https://...), turn, bar, hour 13, theirs or off");
        }
        for (const std::string& page : g_pages)
            x3cef_poll(page.c_str());
        x3cef_poll(kHint);
        if (!g_row.empty() && !g_pages.empty())
            add_panels(), walk_up();
        if (frames >= 0 && ++frames % 30 == 0) // a web site is not told
            for (const std::string& page : g_pages)
                x3cef_send(page.c_str(), ("{\"frames\":" + std::to_string(frames) + "}").c_str());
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
