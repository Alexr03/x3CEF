// Pages on screens in the world, without the game: its functions at their addresses are stood in for by the ones below,
// with a texture whose pixels lie in tiles, as the console's do.
#pragma once

#include "game.hpp"

#include "x3cef.h"

#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace screen_game {

constexpr int kWidth = 320, kHeight = 180, kAcross = 384, kDown = 256; // 128 x 128 tiles
char* g_game;
bool g_rows = false, g_red_first = false, g_locked = false, g_nothing = false;
int g_next = 100, g_requests = 0, g_released = 0, g_writes = 0;
std::map<int, std::pair<int, int>> g_targets;
std::map<std::uint64_t, int> g_bound; // entity's first half and part -> target
struct Sprite {
    int target;
    float x, y, w, h;
};
std::vector<Sprite> g_sprites;
std::vector<std::uint32_t> g_memory;
alignas(8) unsigned char g_texture[0x80];
std::uint64_t g_key = 0;
std::uint32_t g_name = 0;

int& render_id() { return *reinterpret_cast<int*>(g_game + 0x9E24988); }
std::size_t place(int x, int y) // each tile's pixels in Z order
{
    if (g_rows)
        return static_cast<std::size_t>(y) * kAcross + x;
    std::size_t in = 0;
    for (int bit = 0; bit < 7; ++bit)
        in |= static_cast<std::size_t>(x >> bit & 1) << (2 * bit) | static_cast<std::size_t>(y >> bit & 1) << (2 * bit + 1);
    return static_cast<std::size_t>(y / 128 * (kAcross / 128) + x / 128) * 128 * 128 + in;
}
std::uint32_t pixel(int x, int y) // 0xRRGGBB
{
    const std::uint32_t p = g_memory[place(x, y)];
    return g_red_first ? (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF) : p & 0xFFFFFF;
}

struct Frame {
    std::uint64_t *in, *out;
    int count;
};
float number(std::uint64_t cell)
{
    float f;
    std::memcpy(&f, &cell, 4);
    return f;
}
void allocate(Frame* f)
{
    CHECK(f->count == 4 && f->in[2] == 0x1C);
    g_targets[++g_next] = {static_cast<int>(f->in[0]), static_cast<int>(f->in[1])};
    f->out[0] = static_cast<std::uint64_t>(g_next);
}
void deallocate(Frame* f) { CHECK(f->count == 1 && g_targets.erase(static_cast<int>(f->in[0])) == 1); }
void put_on(Frame* f)
{
    CHECK(f->count == 4 && f->in[2] < 4);
    const int id = static_cast<int>(f->in[3]);
    CHECK(id == -1 || g_targets.count(id));
    id == -1 ? static_cast<void>(g_bound.erase(f->in[0] * 4 + f->in[2])) : static_cast<void>(g_bound[f->in[0] * 4 + f->in[2]] = id);
}
void draw_on(Frame* f) { render_id() = static_cast<int>(f->in[0]); }
void sprite(Frame* f)
{
    CHECK(f->count == 15 && f->in[0] == g_key && f->in[1] == g_name);
    g_sprites.push_back({render_id(), number(f->in[2]), number(f->in[3]), number(f->in[4]), number(f->in[5])});
}
void model(Frame* f) { f->out[0] = f->in[0] == 2 ? 0x7B6178E02AEE5083 : 1; } // 2 is a prop_am_tv_01a

std::uint32_t big(const unsigned char* p) { return static_cast<std::uint32_t>(p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]); }
int request(void*, int* slot, const unsigned char* asked) // reads the PNG, which has one IDAT of stored blocks
{
    const unsigned char* png;
    std::uint32_t size;
    std::memcpy(&g_key, asked, 8);
    std::memcpy(&png, asked + 0x18, 8);
    std::memcpy(&size, asked + 0x20, 4);
    const std::string name(reinterpret_cast<const char*>(asked + 8), asked[0x17] & 0x7F);
    g_name = 0;
    for (const char c : name)
        g_name += static_cast<unsigned char>(c), g_name += g_name << 10, g_name ^= g_name >> 6;
    g_name += g_name << 3, g_name ^= g_name >> 11, g_name += g_name << 15;
    ++g_requests;
    CHECK(size > 60 && !std::memcmp(png, "\x89PNG\r\n\x1a\n", 8) && !std::memcmp(png + 12, "IHDR", 4) && big(png + 16) == kWidth && big(png + 20) == kHeight && !std::memcmp(png + 37, "IDAT", 4));
    std::vector<unsigned char> raw;
    for (const unsigned char* p = png + 41 + 2;; ) {
        const std::size_t length = p[1] | p[2] << 8;
        CHECK((length ^ (p[3] | p[4] << 8)) == 0xFFFF);
        raw.insert(raw.end(), p + 5, p + 5 + length);
        const bool last = p[0] & 1;
        p += 5 + length;
        if (last)
            break;
    }
    CHECK(raw.size() == static_cast<std::size_t>(kHeight) * (kWidth * 4 + 1));
    g_memory.assign(kAcross * kDown, 0);
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x) {
            const unsigned char* p = raw.data() + static_cast<std::size_t>(y) * (kWidth * 4 + 1) + 1 + x * 4;
            g_memory[place(x, y)] = static_cast<std::uint32_t>(p[3]) << 24 | (g_red_first ? p[0] | p[1] << 8 | p[2] << 16 : p[2] | p[1] << 8 | p[0] << 16);
        }
    *slot = 7;
    return 4;
}
bool ready(void*, unsigned slot)
{
    static int asked = 0;
    CHECK(slot == 7);
    return ++asked % 3 == 0;
}
bool failed(void*, unsigned) { return false; }
void release(void*, unsigned) { ++g_released; }
void* lookup(std::uint64_t key, std::uint32_t name)
{
    CHECK(key == g_key && name == g_name);
    return g_nothing ? nullptr : g_texture;
}
bool lock(unsigned char* l)
{
    void* of;
    std::memcpy(&of, l + 0x30, 8);
    CHECK(of == g_texture && !g_locked && (l[0x3C] == 1 || l[0x3C] == 2));
    g_locked = true;
    g_writes += l[0x3C] == 2;
    void* const memory = g_memory.data();
    const std::uint32_t size = static_cast<std::uint32_t>(g_memory.size() * 4);
    std::memcpy(l, &memory, 8);
    std::memcpy(l + 0x18, &size, 4);
    return true;
}
void unlock(unsigned char*) 
{
    CHECK(g_locked);
    g_locked = false;
}

template <class F>
void stand_in(std::uint32_t at, F* function)
{
    unsigned char jump[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; // mov rax, function; jmp rax
    std::memcpy(jump + 2, &function, 8);
    std::memcpy(g_game + at, jump, sizeof jump);
}

} // namespace screen_game

static void screens(const std::function<bool(const std::function<bool()>&, int)>& until, int port, const std::function<bool(const char*)>& asked)
{
    using namespace screen_game;
    struct {
        std::uint64_t a, b;
    } first{1, 5}, second{2, 5}, third{3, 5};
    CHECK(!x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0)); // no game of the known build
    CHECK(!x3cef_screen_put("screen", &first, nullptr) && !x3cef_screen_draw("screen", 0, 0, 1, 1));

    g_game = static_cast<char*>(VirtualAlloc(nullptr, 0xB06D000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(g_game);
    *reinterpret_cast<void**>(g_game + 0x78D5450) = g_game;
    stand_in(0x3C052D0, &allocate), stand_in(0x3C06EF0, &deallocate), stand_in(0x3C17F90, &put_on), stand_in(0x44C3F40, &draw_on), stand_in(0x3C07B10, &sprite), stand_in(0x3C0A460, &model);
    stand_in(0x274DD60, &request), stand_in(0x274E030, &ready), stand_in(0x274E0A0, &failed), stand_in(0x274D7F0, &release);
    stand_in(0x3C2B660, &lookup), stand_in(0x5121690, &lock), stand_in(0x4E8ABE0, &unlock);
    *reinterpret_cast<std::uint16_t*>(g_texture + 0x10) = 0x980;
    *reinterpret_cast<std::uint16_t*>(g_texture + 0x38) = kWidth;
    *reinterpret_cast<std::uint16_t*>(g_texture + 0x3A) = kHeight;
    g_texture[0x42] = 1;
    reinterpret_cast<void(__cdecl*)(void*)>(GetProcAddress(GetModuleHandleW(L"x3CEF.dll"), "x3cef_test_game"))(g_game);

    CHECK(!x3cef_screen("screen", "screen-ui/index.html", 8, 8, 0) && !x3cef_screen("screen", "screen-ui/none.html", kWidth, kHeight, 0) && !g_requests);
    static std::string seen;
    x3cef_on("screen", "seen", [](x3cef_call call, const char* json, void*) { seen = json, x3cef_reply(call, nullptr); }, nullptr);
    auto go_on = [&](const std::function<bool()>& so) {
        return until([&] {
            g_sprites.clear();
            render_id() = 1;
            x3cef_poll("screen");
            CHECK(render_id() == 1);
            return so();
        }, 25);
    };
    auto shown = [&](std::uint32_t corner) {
        return pixel(5, 5) == 0xFF0000 && pixel(kWidth - 5, 5) == 0x00FF00 && pixel(5, kHeight - 5) == 0x0000FF && pixel(kWidth - 5, kHeight - 5) == corner && pixel(kWidth / 2, kHeight / 2) == 0x102030;
    };

    for (const auto& [rows, red_first] : {std::pair{false, false}, {false, true}, {true, false}}) {
        g_rows = rows, g_red_first = red_first;
        CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0));
        CHECK(x3cef_screen_put("screen", &first, nullptr) && x3cef_screen_put("screen", &second, nullptr) && x3cef_screen_put("screen", &third, nullptr));
        CHECK(g_targets.size() == 2 && g_bound[4] == g_bound[12] && g_bound[4] != g_bound[8]); // the 01a sees a part only, so it has a target of its own
        CHECK(g_targets[g_bound[4]] == std::pair(kWidth, kHeight) && g_targets[g_bound[8]] == std::pair(kWidth, kHeight * 16 / 9));
        CHECK(go_on([&] { return shown(0xFFFFFF); }));
        CHECK(g_sprites.size() == 2 && g_sprites[0].h == 1 && g_sprites[0].y == 0.5f && g_sprites[1].y == 0.25f + 0.5625f / 2 && g_sprites[1].h == 0.5625f);
        seen.clear();
        CHECK(x3cef_send("screen", "{\"colour\":\"#ff8000\"}"));
        CHECK(go_on([&] { return shown(0xFF8000) && !seen.empty(); }));
        std::printf("%s, %s first: shown; the page says %s\n", rows ? "rows" : "tiles", red_first ? "red" : "blue", seen.c_str());
        CHECK(seen == R"({"outside":"refused","stranger":403,"calls":"undefined"})" || seen == R"({"outside":"refused","stranger":"refused","calls":"undefined"})");
        CHECK(!x3cef_focus("screen", 1, 1));
        const int writes = g_writes; // a page that stands still costs nothing
        const ULONGLONG start = GetTickCount64();
        CHECK(go_on([&] { return GetTickCount64() - start > 1000; }) && g_writes <= writes + 2);
        CHECK(x3cef_screen_draw("screen", 0, 0, 0.5f, 0.5f) && g_sprites.back().x == 0.25f);
        CHECK(x3cef_screen_take("screen", &first) && !g_bound.count(4) && x3cef_screen_take("screen", nullptr) && g_bound.empty() && !x3cef_screen_take("screen", nullptr));
        x3cef_screen_put("screen", &first, nullptr);
    }
    // Another mod's page may not come on it
    CHECK(x3cef_page("tester", "tester-ui/index.html", 0) && x3cef_send("screen", "{\"go\":\"https://x3cef-tester/index.html\"}"));
    CHECK(x3cef_send("screen", "{\"colour\":\"#123456\"}") && go_on([&] { return shown(0x123456); }));
    // What the mod says is for its own page, not for a web site the screen has gone to
    CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, X3CEF_NETWORK) && x3cef_screen_put("screen", &first, nullptr));
    CHECK(x3cef_send("screen", ("{\"go\":\"http://127.0.0.1:" + std::to_string(port) + "/site\"}").c_str()) && go_on([&] { return asked("/there"); }));
    CHECK(x3cef_send("screen", "{\"colour\":\"#123456\"}"));
    const ULONGLONG told = GetTickCount64();
    CHECK(go_on([&] { return GetTickCount64() - told > 1500; }) && !asked("/told"));
    CHECK(x3cef_remove("screen") && g_targets.empty() && g_bound.empty() && g_released == g_requests && !x3cef_screen_draw("screen", 0, 0, 1, 1));

    g_nothing = true; // the game makes no texture: said, and nothing drawn
    CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0) && x3cef_screen_put("screen", &first, nullptr));
    const ULONGLONG start = GetTickCount64();
    CHECK(go_on([&] { return GetTickCount64() - start > 1000; }) && g_sprites.empty() && !x3cef_screen_draw("screen", 0, 0, 1, 1));
    std::puts("screens: all as wanted");
}
