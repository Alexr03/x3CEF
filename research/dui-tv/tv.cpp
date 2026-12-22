// Research, not part of x3CEF: a still picture on a television in the world, the first step of docs/dui.md.
// Build 1.0.2.1 with ViceHook, whose script thread, native calls and object spawning it borrows.
//
// F4 sets out a row of televisions in front of the player and draws x3cef-tv.png on every one that has a
// screen, and in the corner of the player's own (so the log and the eye can tell the picture from the
// screen). F4 again makes the target the other way (its fourth argument is not understood); a third time stops.
// Everything goes to x3cef-tv.log, each step before it is made.
#include <windows.h>

#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

extern "C" __declspec(dllexport) int x3cef_tv_press = 0; // set to 1 instead of pressing F4, for trying this without the game

namespace {

constexpr std::uint32_t kBuild = 1794606036; // 1.0.2.1

// The game's loader for pictures in memory (its photo gallery's), and the lookup its sprites use. RVAs.
constexpr std::uint32_t kLoader = 0x78D5450, kRequest = 0x274DD60, kReady = 0x274E030, kFailed = 0x274E0A0, kLookup = 0x3C2B660;
constexpr std::uint32_t kRenderId = 0x9E24988; // where SET_TEXT_RENDER_ID keeps what is drawn on now

namespace native {
constexpr std::uint64_t player_ped = 0x6471F11FF69D8A77, coords = 0x6C660BB25792A0F9, heading = 0x91D0AAF83DCF226A, forward = 0xA44F6468DBED263F,
                        set_heading = 0xBA3B9AE430D463F9, freeze = 0x294E68AB82610485, request_model = 0x9DB903CF05D701C5, model_loaded = 0x622A2E49ED7C4747,
                        screens_of_model = 0xBB2B5BD41887D70D, allocate = 0x1C97BB4B57671734, deallocate = 0xB349B42239365CDF, bind = 0x8322B5196D98C143,
                        bound = 0x05DB53CE80F94EE6, ready = 0xDFBDBA6EC647BCFA, draw_on = 0xD72A98A81AAF321E, sprite = 0x9F47B86CD5A28148;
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

constexpr std::uint32_t name32(const char* text)
{
    std::uint32_t h = 0;
    for (; *text; ++text) {
        h += static_cast<unsigned char>(*text);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

const char kPicture[] = "x3cef_tv";
const char* const kModels[] = {
    "prop_am_tv_01a", "prop_am_tv_02a", "prop_am_tv_02b", "prop_am_tv_02d", "prop_am_tv_03a", "prop_am_tv_03b", "prop_am_tv_04a", "prop_am_tv_04b",
    "prop_am_tv_05a", "prop_am_tv_07a", "prop_am_tv_08b", "prop_am_tv_10a", "prop_am_tv_11a", "prop_am_tv_menu_01a", "prop_am_monitor_crt_01a",
    "prop_am_monitor_lcd_01a", "prop_am_monitor_lcd_01d", "prop_am_monitor_lcd_01g", "le_screen_tv_16x9_02a", "le_screen_b_bank_lombank_tv_16x9_01a",
    "le_screen_b_boardwalk_hotel_tv_16x9_01a", "le_screen_b_cougars_cave_tv_16x9_01a", "le_screen_b_busstop_01a", "le_screen_am_till_16x9_01a"};
constexpr int kMost = 8; // televisions in the row

HMODULE g_self = nullptr;
std::wstring g_folder;
std::uintptr_t g_base = 0;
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
void* (*vh_base)() = nullptr;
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

// The game's own functions, under a guard: false when one faulted.
struct Picture {
    std::uint64_t key;
    unsigned char name[16]; // short, so inside; the last byte is its length and 0x80
    const unsigned char* bytes;
    std::uint32_t size, scale;
    unsigned char compress, custom, pad[6];
    std::uint64_t decoder[2];
};
static_assert(sizeof(Picture) == 64 && offsetof(Picture, bytes) == 0x18 && offsetof(Picture, compress) == 0x28);

bool ask(const Picture* picture, int* slot, int* answer)
{
    __try {
        void* loader = *reinterpret_cast<void**>(g_base + kLoader);
        if (!loader)
            return false;
        *answer = reinterpret_cast<int (*)(void*, int*, const Picture*)>(g_base + kRequest)(loader, slot, picture);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int state(int slot) // 1 there, 0 not yet, -1 failed, -2 a fault
{
    __try {
        void* loader = *reinterpret_cast<void**>(g_base + kLoader);
        if (reinterpret_cast<bool (*)(void*, unsigned)>(g_base + kFailed)(loader, static_cast<unsigned>(slot)))
            return -1;
        return reinterpret_cast<bool (*)(void*, unsigned)>(g_base + kReady)(loader, static_cast<unsigned>(slot)) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -2;
    }
}
void* texture()
{
    __try {
        return reinterpret_cast<void* (*)(std::uint64_t, std::uint32_t)>(g_base + kLookup)(name64(kPicture), name32(kPicture));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

std::vector<unsigned char> g_png; // the loader reads it later: it stays
bool load_picture()
{
    if (texture())
        return true;
    if (std::FILE* file = _wfopen((g_folder + L"x3cef-tv.png").c_str(), L"rb")) {
        std::fseek(file, 0, SEEK_END);
        g_png.resize(static_cast<std::size_t>(std::ftell(file)));
        std::rewind(file);
        g_png.resize(std::fread(g_png.data(), 1, g_png.size(), file));
        std::fclose(file);
    }
    if (g_png.size() < 16) {
        say("x3cef-tv.png is not beside this DLL");
        return false;
    }
    Picture picture{};
    picture.key = name64(kPicture);
    std::memcpy(picture.name, kPicture, sizeof kPicture - 1);
    picture.name[15] = static_cast<unsigned char>((sizeof kPicture - 1) | 0x80);
    picture.bytes = g_png.data();
    picture.size = static_cast<std::uint32_t>(g_png.size());
    picture.scale = 1;
    picture.compress = 1;
    int slot = -1, answer = -1;
    say("picture: asking the game's loader for %zu bytes", g_png.size());
    const bool asked = ask(&picture, &slot, &answer);
    say("picture: %s, answer %d (4 is taken), slot %d", asked ? "asked" : "FAULT or no loader", answer, slot);
    if (!asked || slot < 0)
        return false;
    // The request is never released: it is what keeps the texture.
    int now = 0;
    for (int i = 0; i < 300 && !(now = state(slot)); ++i)
        vh_wait(0);
    void* const found = texture();
    say("picture: state %d (1 is there), the sprites' lookup gives %p", now, found);
    return found != nullptr;
}

struct Television {
    const char* model;
    Entity entity;
    int screens; // as the game says; how many or a name's hash is not known
    int slots() const { return screens > 0 && screens < 4 ? screens : 4; }
};
std::vector<Television> g_row;

void set_out_row()
{
    const Entity ped = call<Entity>(native::player_ped);
    const Vector at = call<Vector>(native::coords, ped, 1), ahead = call<Vector>(native::forward, ped);
    const float facing = call<float>(native::heading, ped);
    say("player at %.1f %.1f %.1f, facing %.0f", at.x, at.y, at.z, facing);
    for (const char* model : kModels)
        call(native::request_model, name64(model), 0);
    int patience = 240; // frames, for all of them together: a name that is no model never loads
    for (const char* model : kModels) {
        const std::uint64_t key = name64(model);
        bool there = false;
        for (; !(there = (call(native::model_loaded, key) & 0xFF) != 0) && patience > 0; --patience)
            vh_wait(0);
        const int screens = there ? call<int>(native::screens_of_model, key) : 0;
        say("%s: %s, screens %d", model, there ? "loaded" : "not loaded", screens);
        if (!screens || g_row.size() == kMost)
            continue;
        // Three metres ahead, a metre and a half apart, the middle of the row before the player.
        const float aside = (static_cast<float>(g_row.size()) - (kMost - 1) / 2.0f) * 1.5f;
        const Vector place{at.x + ahead.x * 3 + ahead.y * aside, at.y + ahead.y * 3 - ahead.x * aside, at.z, 0};
        Television tv{model, {}, screens};
        say("%s: placing", model);
        if (!vh_spawn(key, place, &tv.entity) || !(tv.entity.a | tv.entity.b)) {
            say("%s: could not be placed", model);
            continue;
        }
        call(native::freeze, tv.entity, 1);
        call(native::set_heading, tv.entity, facing); // props show their front to the south at 0, so to the player
        g_row.push_back(tv);
    }
    say("%zu televisions stand", g_row.size());
}

int g_target = -1;
void let_go()
{
    if (g_target < 0)
        return;
    say("letting go of target %d", g_target);
    for (const Television& tv : g_row)
        for (int slot = 0; slot < tv.slots(); ++slot)
            call(native::bind, tv.entity, slot, -1);
    call(native::deallocate, g_target);
    g_target = -1;
}
bool make_target(int way)
{
    say("target: allocating 512 x 512 RGBA8, fourth argument %d", way);
    g_target = call<int>(native::allocate, 512, 512, 0x1C, way);
    say("target: id %d", g_target);
    if (g_target < 0)
        return false;
    for (const Television& tv : g_row)
        for (int slot = 0; slot < tv.slots(); ++slot) {
            call(native::bind, tv.entity, slot, g_target);
            say("%s, slot %d: bound, the game says id %d", tv.model, slot, call<int>(native::bound, tv.entity, slot));
        }
    return true;
}

void draw(float x, float y, float w, float h)
{
    call(native::sprite, name64(kPicture), name32(kPicture), x, y, w, h, 0.0f, 255, 255, 255, 255, 0.0f, 0.0f, 1.0f, 1.0f);
}

bool pressed()
{
    if (std::exchange(x3cef_tv_press, 0))
        return true;
    static bool was = false;
    DWORD owner = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    const bool down = owner == GetCurrentProcessId() && (GetAsyncKeyState(VK_F4) & 0x8000) && !(GetAsyncKeyState(VK_MENU) & 0x8000);
    return down && !std::exchange(was, down) ? true : (was = down, false);
}

void script()
{
    g_base = reinterpret_cast<std::uintptr_t>(vh_base());
    say("ViceHook's script runs; game build %u, base %p", vh_version(), reinterpret_cast<void*>(g_base));
    bool good = vh_version() == kBuild && g_base;
    for (const std::uint64_t id : {native::player_ped, native::coords, native::heading, native::forward, native::set_heading, native::freeze, native::request_model,
                                   native::model_loaded, native::screens_of_model, native::allocate, native::deallocate, native::bind, native::bound, native::ready,
                                   native::draw_on, native::sprite})
        if (!vh_exists(id)) {
            say("native %016llX is not in this game", static_cast<unsigned long long>(id));
            good = false;
        }
    say(good ? "ready: F4 in the world" : "this does nothing here");
    int step = 0, frames = 0;
    bool picture = false;
    for (;; vh_wait(0)) {
        if (!good)
            continue;
        if (pressed()) {
            step = (step + 1) % 3;
            say("--- F4: step %d", step);
            let_go();
            frames = 0;
            if (step) {
                picture = picture || load_picture();
                if (g_row.empty())
                    set_out_row();
                make_target(step - 1);
            }
        }
        if (!step || !picture)
            continue;
        draw(0.12f, 0.14f, 0.2f, 0.2f); // on the player's own screen
        if (g_target >= 0) {
            const int before = *reinterpret_cast<const int*>(g_base + kRenderId);
            call(native::draw_on, g_target);
            draw(0.5f, 0.5f, 1.0f, 1.0f);
            call(native::draw_on, before);
        }
        if (++frames == 1 || frames == 120) {
            say("frame %d drawn", frames);
            for (const Television& tv : g_row)
                say("%s: ready %d", tv.model, static_cast<int>(call(native::ready, tv.entity, 0) & 0xFF));
        }
    }
}

DWORD WINAPI start(void*)
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    g_folder = std::wstring(path).substr(0, std::wstring(path).find_last_of(L'\\') + 1);
    g_log = _wfopen((g_folder + L"x3cef-tv.log").c_str(), L"w");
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
                     find(vh_call, "nativeCall") & find(vh_exists, "nativeExists") & find(vh_spawn, "spawnObject") & find(vh_base, "getGameBase") &
                     find(vh_version, "getGameVersion");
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
