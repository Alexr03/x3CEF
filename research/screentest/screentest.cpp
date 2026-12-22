// Research, not part of x3CEF: a live page on televisions in the world. Build 1.0.2.1 with x3CEF, x3Console, and
// ViceHook, whose script thread and object spawning it borrows.
//
// In x3Console: x3cef_screentest       a row of televisions in front of the player, each with the page
//               x3cef_screentest 2     the same with the other models
//               x3cef_screentest turn  the row faces the other way
//               x3cef_screentest off   takes the page away (the televisions stay)
// Each step goes to x3cef-screentest.log before it is made.
#include "x3cef.h"
#include "x3console.h"

#include <windows.h>

#include <bit>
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
                        screens_of_model = 0xBB2B5BD41887D70D;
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

const char kName[] = "screentest";
const std::vector<const char*> kRows[] = {
    {"prop_am_tv_01a", "prop_am_tv_02a", "prop_am_tv_02b", "prop_am_tv_02d", "prop_am_tv_03a", "prop_am_tv_03b", "prop_am_tv_04a", "prop_am_tv_04b"},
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

std::vector<Entity> g_row;
float g_facing = 0;

void set_out_row(const std::vector<const char*>& models)
{
    g_row.clear();
    const Entity ped = call<Entity>(native::player_ped);
    const Vector at = call<Vector>(native::coords, ped, 1), ahead = call<Vector>(native::forward, ped);
    g_facing = call<float>(native::heading, ped);
    say("player at %.1f %.1f %.1f, facing %.0f", at.x, at.y, at.z, g_facing);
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
        g_row.push_back(tv);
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
    for (const std::uint64_t id : {native::player_ped, native::coords, native::heading, native::forward, native::set_heading, native::freeze, native::request_model,
                                   native::model_loaded, native::screens_of_model})
        good = good && vh_exists(id);
    if (!good)
        say("not the game this was written for: it does nothing");
    for (int frames = 0; good; vh_wait(0)) {
        if (!commands && (commands = x3console_register("x3cef_screentest", "[1|2|turn|off]", "a live page on a row of televisions in front of you", &ask, nullptr) != 0))
            say("ready: x3cef_screentest in x3Console");
        std::string asked;
        {
            std::lock_guard held(g_lock);
            asked.swap(g_asked);
        }
        if (asked == "off") {
            answer(x3cef_remove(kName) ? "screen test off" : "no screen test is on");
        } else if (asked == "turn") {
            g_facing += 180;
            for (const Entity& tv : g_row)
                call(native::set_heading, tv, g_facing);
            answer("the row is turned");
        } else if (asked == "1" || asked == "2") {
            answer("screen test, row " + asked);
            frames = 0;
            if (x3cef_screen(kName, "x3cef-screentest-ui/index.html", 1024, 576, 0))
                set_out_row(kRows[asked[0] - '1']);
            else
                answer("x3CEF made no screen: x3cef.log says why");
        } else if (!asked.empty()) {
            answer("x3cef_screentest, then 1, 2, turn or off");
        }
        x3cef_poll(kName);
        x3cef_screen_draw(kName, 0.02f, 0.04f, 0.2f, 0.2f); // on the player's own screen too
        if (++frames % 30 == 0)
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
