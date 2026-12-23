// Pages on screens in the world, without the game: its functions at their addresses are stood in for by the ones below.
// Its textures have rows longer than the picture's.
#pragma once

#include "game.hpp"

#include "x3cef.h"

#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

static int tap(int vk);
static int pointer(UINT message, int dx, int dy, int data);

namespace screen_game {

constexpr int kWidth = 320, kHeight = 180, kAcross = 384;
char* g_game;
bool g_locked = false, g_nothing = false, g_refuses = false;
int g_requests = 0, g_released = 0, g_writes = 0, g_made = 0, g_dropped = 0;
std::map<int, std::pair<int, int>> g_targets;
std::map<std::uint64_t, int> g_bound; // entity's first half and part -> target
struct Sprite {
    int target;
    float x, y, w, h;
    int light;
};
std::vector<Sprite> g_sprites;
std::vector<std::uint32_t> g_memory(kAcross * kHeight), g_light_memory(kAcross * kHeight);
alignas(8) unsigned char g_texture[0x80], g_ours[0x80], g_light[0x80]; // the loader's, and the two x3CEF has made
struct {
    char head[0x30];
    void** textures;
    std::uint16_t count = 1;
} g_dictionary;
void *g_textures[1], *g_found = &g_dictionary;
struct {
    std::uint64_t key;
    std::uint32_t index, next;
} g_nodes[2];
std::uint32_t g_buckets[1] = {1};
std::uint64_t g_key = 0;
std::uint32_t g_name = 0;

int g_targets_lock = 0;
std::uint16_t& word(std::uint32_t at) { return *reinterpret_cast<std::uint16_t*>(g_game + at); }
int& render_id() { return *reinterpret_cast<int*>(g_game + 0x9E24988); }
std::uint32_t pixel(int x, int y) // 0xRRGGBB
{
    const std::uint32_t p = g_memory[static_cast<std::size_t>(y) * kAcross + x];
    return (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF);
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
    CHECK(g_targets_lock == 1 && !f->in[3]);
    const int id = word(0x765F6A8) + 35; // as the game does it: the same one each time, unless told another
    g_targets[id] = {static_cast<int>(f->in[0]), static_cast<int>(f->in[1])};
    f->out[0] = static_cast<std::uint64_t>(id);
}
void enter(void* lock) { CHECK(lock == g_game + 0xAAD44E0 || (lock == g_game + 0x7663CC0 && !g_targets_lock++)); }
void leave(void* lock) { CHECK(lock == g_game + 0xAAD44E0 || (lock == g_game + 0x7663CC0 && !--g_targets_lock)); }
void deallocate(Frame* f) { CHECK(f->count == 1 && g_targets.erase(static_cast<int>(f->in[0])) == 1); }
void put_on(Frame* f)
{
    CHECK(f->count == 4 && f->in[2] < 4);
    const int id = static_cast<int>(f->in[3]);
    CHECK(id == -1 || g_targets.count(id));
    id == -1 ? static_cast<void>(g_bound.erase(f->in[0] * 4 + f->in[2])) : static_cast<void>(g_bound[f->in[0] * 4 + f->in[2]] = id);
}
void draw_on(Frame* f) { render_id() = static_cast<int>(f->in[0]); }
int g_hour = 23;
void hour(Frame* f) { f->out[0] = g_hour; }
void minute(Frame* f) { f->out[0] = 30; }
void sprite(Frame* f)
{
    CHECK(f->count == 15 && f->in[0] == g_key && f->in[1] == g_name);
    g_sprites.push_back({render_id(), number(f->in[2]), number(f->in[3]), number(f->in[4]), number(f->in[5]), static_cast<int>(f->in[7])});
}
void model(Frame* f) { f->out[0] = f->in[0] == 2 ? 0x7B6178E02AEE5083 : f->in[0] == 101 || f->in[0] == 102 ? 0xD0DA91E7FD8CD114 : 1; } // a prop_am_tv_01a, and a le_screen_tv_16x9_02a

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
    g_nodes[0] = {g_key, 41, ~0u}, g_nodes[1] = {1, 40, 0};
    g_textures[0] = g_texture;
    g_dictionary.textures = g_textures;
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
void release(void*, unsigned)
{
    CHECK(g_textures[0] == g_texture); // the loader has its own back
    ++g_released;
}
void* lookup(std::uint64_t key, std::uint32_t name)
{
    CHECK(key == g_key && name == g_name);
    return g_nothing ? nullptr : g_textures[0];
}
void* dictionary_at(void* of, std::uint32_t index)
{
    CHECK(of == g_game + 0xAB42E88 && index == 41);
    return &g_found;
}
void* make(void*, const std::uint16_t* what, unsigned char pool, int, const void* const* first, int use, unsigned char kept, const void* clear, void*, void*)
{
    CHECK(what[0] == kWidth && what[1] == kHeight && pool == 3 && use == 8 && kept == 1 && first[0] && reinterpret_cast<std::uint64_t>(first[1]) == kWidth * kHeight * 4 && clear);
    if (g_refuses)
        return nullptr;
    ++g_made;
    const unsigned char format = reinterpret_cast<const unsigned char*>(what)[7];
    CHECK(format == 28 || format == 29);
    (format == 28 ? g_memory : g_light_memory).assign(static_cast<std::size_t>(kAcross) * kHeight, 0);
    return format == 28 ? g_ours : g_light;
}
void drop(void* texture)
{
    CHECK(texture == g_ours || texture == g_light);
    ++g_dropped;
}
bool lock(unsigned char* l)
{
    void* of;
    std::memcpy(&of, l + 0x30, 8);
    CHECK((of == g_ours || of == g_light) && !g_locked && l[0x3C] == 2);
    g_locked = true;
    ++g_writes;
    void* const memory = (of == g_ours ? g_memory : g_light_memory).data();
    const std::uint32_t size = static_cast<std::uint32_t>(g_memory.size() * 4), row = kAcross * 4;
    std::memcpy(l, &memory, 8);
    std::memcpy(l + 8, &row, 4);
    std::memcpy(l + 0x18, &size, 4);
    return true;
}
void unlock(unsigned char*) 
{
    CHECK(g_locked);
    g_locked = false;
}

// Two lit panels of one model, and a television that leans. 101 and 102 are the panels, 103 the television.
struct Materials {
    std::uint64_t words[4]{}, list[1]{}, material[4]{}, buffers[1]{}, places[2]{};
    float light[4]{0, 1, 0, 0};
};
Materials g_shared, g_own[2];
alignas(8) unsigned char g_effect[0xC90], g_kind[0x60], g_settings[48], g_layout[96], g_props[3][0x100], g_model[0x68], g_drawn[3][0x140], g_drawable[2][0x60], g_info[0x20], g_record[0xA0], g_mesh[0x30];
std::uint64_t g_view[4], g_node[2], g_mesh_list[1], g_meshes[1];
float g_boxes[24] = {-1, -1, -1, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, -0.4f, -0.2f, -0.7f, 0, 0.4f, -0.1f, -0.3f, 0};
std::uint16_t g_uses[2] = {0, 2};
template <class T>
void write(void* to, std::size_t at, T value) { std::memcpy(static_cast<char*>(to) + at, &value, sizeof value); }
void link(Materials& m)
{
    m.words[2] = reinterpret_cast<std::uint64_t>(m.list), m.words[3] = 1, m.list[0] = reinterpret_cast<std::uint64_t>(m.material);
    m.material[0] = reinterpret_cast<std::uint64_t>(g_effect), m.material[1] = reinterpret_cast<std::uint64_t>(m.buffers), m.material[2] = reinterpret_cast<std::uint64_t>(m.places);
    m.buffers[0] = reinterpret_cast<std::uint64_t>(m.light);
}
void* prop(const std::uint64_t* entity) { return entity[0] > 100 && entity[0] < 104 ? g_props[entity[0] - 101] : nullptr; }
void* own(unsigned char* drawn)
{
    const int i = drawn == g_drawn[1];
    CHECK(!(drawn[0x127] & 0x10) && drawn == g_drawn[i]);
    drawn[0x127] |= 0x10;
    g_own[i] = g_shared;
    link(g_own[i]);
    return &g_own[i];
}
unsigned char* television_of(unsigned char* prop) { return prop == g_props[1] ? g_props[2] : nullptr; }
void name_of(unsigned char* prop, std::uint64_t* out, int kind)
{
    CHECK(kind == 2 && prop == g_props[2]);
    out[0] = 103, out[1] = 7;
}
std::uint32_t g_states[3] = {0x3FFFF, 0x3FFFF, 0x3FFFF};
struct {
    void* first = g_props;
    std::uint32_t apart = sizeof g_props[0], count = 3, none[6]{};
    void* states = g_states;
    std::uint64_t mask = 0x1FFFF;
} g_pool;
void* find_own(unsigned char* drawn) { return &g_own[drawn == g_drawn[1]]; }
void drop_own(unsigned char* drawn) { drawn[0x127] &= 0xEF; }
std::uint64_t g_table[66]; // the functions of what is drawn, from the third on
std::uint64_t make_anew(unsigned char* drawn, const void* entity) // as the game does for each frame
{
    CHECK(entity == &g_table);
    drop_own(drawn);
    return 9;
}
unsigned long long shows(int i) // the picture on that panel in the next frame
{
    auto* const table = *reinterpret_cast<std::uint64_t (***)(unsigned char*, const void*)>(g_drawn[i]);
    CHECK(table[43](g_drawn[i], &g_table) == 9);
    return g_drawn[i][0x127] & 0x10 ? g_own[i].places[1] : g_shared.places[1];
}
void set_picture(std::uint64_t* material, std::uint16_t place, unsigned char kind, std::uint64_t view, std::uint64_t kept)
{
    CHECK(!kind && !kept && place == 1 && material != g_shared.material);
    reinterpret_cast<std::uint64_t*>(material[2])[place] = view;
}
void set_light(std::uint64_t* material, unsigned char setting, const float* value, std::size_t size)
{
    CHECK(setting == 3 && size == 4 && material != g_shared.material);
    reinterpret_cast<float*>(reinterpret_cast<std::uint64_t*>(material[1])[0])[1] = *value;
}
void furnish()
{
    link(g_shared);
    g_shared.places[0] = g_shared.places[1] = 5;
    write(g_effect, 0, &g_kind[0]), write(g_effect, 0xC88, &g_layout[0]);
    g_kind[4] = 3, write(g_kind, 0x50, &g_settings[0]);
    write(g_settings, 0, 0xC8E8C282u), write(g_settings, 16, 0xAD65ABA5u), write(g_settings, 24, std::uint16_t(1)), write(g_settings, 32, 0x5EEBED48u), write(g_settings, 42, std::uint16_t(1)), g_settings[44] = 3;
    write(g_layout, 0, std::uint16_t(1)), write(g_layout, 2 * 24 + 12, std::uint16_t(4));
    write(g_light, 0x28, &g_view[0]), g_view[1] = reinterpret_cast<std::uint64_t>(g_light);
    g_table[45] = reinterpret_cast<std::uint64_t>(&make_anew);
    for (int i = 0; i < 3; ++i)
        write(g_drawn[i], 0, &g_table[2]), write(g_props[i], 0x28, &g_drawn[i][0]), write(g_drawn[i], 8, &g_drawable[i / 2][0]);
    write(g_drawable[0], 0x10, &g_shared);
    write(g_props[2], 0x20, &g_info[0]), write(g_info, 0x10, &g_node[0]), g_node[0] = reinterpret_cast<std::uint64_t>(g_record);
    write(g_record, 0, g_game + 0x659D580), g_record[0x18] = 2, g_record[0x1A] = 1;
    write(g_drawable[1], 0x50, &g_mesh_list[0]), g_mesh_list[0] = reinterpret_cast<std::uint64_t>(g_meshes), g_meshes[0] = reinterpret_cast<std::uint64_t>(g_mesh);
    write(g_mesh, 0x10, std::uint16_t(2)), write(g_mesh, 0x18, &g_boxes[0]), write(g_mesh, 0x20, &g_uses[0]);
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
    stand_in(0x3C052D0, &allocate), stand_in(0x3C06EF0, &deallocate), stand_in(0x3C17F90, &put_on), stand_in(0x44C3F40, &draw_on), stand_in(0x3C07B10, &sprite), stand_in(0x3C0A460, &model), stand_in(0x3CD0E10, &hour), stand_in(0x3CD0E60, &minute);
    stand_in(0x274DD60, &request), stand_in(0x274E030, &ready), stand_in(0x274E0A0, &failed), stand_in(0x274D7F0, &release);
    stand_in(0x3C2B660, &lookup), stand_in(0x5121690, &lock), stand_in(0x4E8ABE0, &unlock);
    stand_in(0x5204E60, &make), stand_in(0x4FB0380, &drop), stand_in(0x3B530, &dictionary_at), stand_in(0x4B40, &enter), stand_in(0x4D9DAB0, &leave);
    stand_in(0x350170, &prop), stand_in(0x2A6520, &name_of), stand_in(0x953850, &television_of), stand_in(0x953A00, &own), stand_in(0x5094FA0, &find_own), stand_in(0x5238060, &drop_own), stand_in(0x4F66840, &set_picture), stand_in(0x4F96890, &set_light);
    furnish();
    *reinterpret_cast<void**>(g_game + 0xABBE7E0) = &g_pool;
    word(0x765F6A8) = 32732, word(0x765F6AA) = 32;
    *reinterpret_cast<void**>(g_game + 0xAB42F18) = g_buckets, *reinterpret_cast<std::uint32_t*>(g_game + 0xAB42F20) = 1, *reinterpret_cast<void**>(g_game + 0xAB42F08) = g_nodes;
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

    for (int round = 0; round < 2; ++round) {
        CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0));
        CHECK(x3cef_screen_put("screen", &first, nullptr) && x3cef_screen_put("screen", &second, nullptr) && x3cef_screen_put("screen", &third, nullptr));
        CHECK(g_targets.size() == 2 && g_bound[4] == g_bound[12] && g_bound[4] != g_bound[8]); // the 01a sees a part only, so it has a target of its own
        CHECK(g_targets[g_bound[4]] == std::pair(kWidth, kHeight) && g_targets[g_bound[8]] == std::pair(kWidth, kHeight * 16 / 9));
        CHECK(go_on([&] { return shown(0xFFFFFF); }));
        CHECK(g_sprites.size() == 2 && g_sprites[0].h == 1 && g_sprites[0].y == 0.5f && g_sprites[1].y == 0.25f + 0.5625f / 2 && g_sprites[1].h == 0.5625f && g_sprites[0].light == 160);
        CHECK(word(0x765F6A8) == 32732 && !g_targets.count(32767) && word(0x765F6AA) <= 32 + 4 * 2 * 2);
        seen.clear();
        CHECK(x3cef_send("screen", "{\"colour\":\"#ff8000\"}"));
        CHECK(go_on([&] { return shown(0xFF8000) && !seen.empty(); }));
        std::printf("shown; the page says %s\n", seen.c_str());
        CHECK(seen == R"({"outside":"refused","stranger":403,"calls":"undefined"})" || seen == R"({"outside":"refused","stranger":"refused","calls":"undefined"})");
        const int writes = g_writes; // a page that stands still costs nothing
        const ULONGLONG start = GetTickCount64();
        CHECK(go_on([&] { return GetTickCount64() - start > 1000; }) && g_writes <= writes + 2);
        // The player types on it, with a cursor drawn into the picture, until Esc
        CHECK(pixel(70, 50) != 0 && tap('W') == 0 && x3cef_focus("screen", 1, 1) && x3cef_focused("screen") == 3 && !x3cef_cursor(nullptr, nullptr));
        CHECK(pointer(WM_MOUSEMOVE, -90, -40, 0) && pointer(WM_LBUTTONDOWN, 0, 0, 0) && pointer(WM_LBUTTONUP, 0, 0, 0) && tap('A') == 2);
        CHECK(go_on([&] { return seen == R"({"typed":"a"})" && pixel(70, 50) == 0 && pixel(71, 52) == 0xFFFFFF; }));
        CHECK(tap(VK_ESCAPE) == 2 && go_on([&] { return !x3cef_focused(nullptr) && pixel(70, 50) != 0; }) && tap('W') == 0);
        CHECK(x3cef_screen_draw("screen", 0, 0, 0.5f, 0.5f) && g_sprites.back().x == 0.25f && g_sprites.back().light == 255);
        CHECK(x3cef_screen_take("screen", &first) && !g_bound.count(4) && x3cef_screen_take("screen", nullptr) && g_bound.empty() && !x3cef_screen_take("screen", nullptr));
        x3cef_screen_put("screen", &first, nullptr);
        // Lit panels: each has materials of its own with the page in them, and those of the model stay as they were
        const std::uint64_t left[2] = {101, 7}, right[2] = {102, 7}, leaning[2] = {103, 7}, view = reinterpret_cast<std::uint64_t>(g_view);
        const std::size_t targets = g_targets.size();
        CHECK(x3cef_screen_put("screen", left, nullptr) && g_targets.size() == targets && go_on([&] { return shows(0) == view; }) && shows(1) == 5 && shows(0) == view && g_light_memory == g_memory);
        CHECK(x3cef_screen_put("screen", right, nullptr) && go_on([&] { return shows(1) == view; }) && g_own[1].places[0] == 5 && g_shared.places[1] == 5 && g_own[1].light[1] == 2.5f && g_shared.light[1] == 1);
        for (const auto [now, light] : {std::pair(12, 7.5f), std::pair(7, 2.5f * std::sqrt(3.0f)), std::pair(23, 2.5f)}) // more by day, half way there at 7:30
            CHECK((g_hour = now, go_on([&] { return shows(1) == view && std::abs(g_own[1].light[1] - light) < 0.001f; })));
        g_drawn[0][0x127] = 0, g_own[0] = {}, write(g_drawn[0], 0, &g_table[2]); // the game made it anew
        CHECK(go_on([&] { return shows(0) == view; }));
        // Another page on it: the one it had is no longer its own to take off
        const auto kept = std::tuple(g_key, g_name, g_nodes[0], g_nodes[1]);
        CHECK(x3cef_screen("other", "screen-ui/index.html", kWidth, kHeight, 0) && x3cef_screen_put("other", right, nullptr) && !x3cef_screen_take("screen", right) && x3cef_screen_take("other", right) && shows(1) == 5);
        x3cef_remove("other");
        std::tie(g_key, g_name, g_nodes[0], g_nodes[1]) = kept;
        CHECK(x3cef_screen_take("screen", left) && !(g_drawn[0][0x127] & 0x10) && shows(0) == 5);
        // A television of the game's has its panel already, which gets the page in its place, and then has its own again
        g_props[1][0x30] = 4, g_props[1][0xB4] = 0x36, write(g_props[1], 0x20, &g_model[0]), write(g_model, 0x60, std::uint64_t(0xD0DA91E7FD8CD114));
        auto* const maps = reinterpret_cast<std::uint64_t*>(g_game + 0x646F9D0);
        std::memcpy(maps - 2, g_table, sizeof g_table), write(g_drawn[1], 0, maps);
        CHECK(x3cef_screen_put("screen", leaning, nullptr) == 2 && go_on([&] { return shows(1) == view; }) && shows(0) == 5 && g_own[1].light[1] == 0.1f);
        CHECK(x3cef_screen_take("screen", leaning) && shows(1) == 5 && *reinterpret_cast<std::uint64_t**>(g_drawn[1]) == maps);
        write(g_drawn[1], 0, &g_table[2]);
        // Found by where it is, and its panel not
        const float here[3] = {-2255, -5270, 4};
        std::uint64_t found[4]{};
        const float place[3] = {-15, -23, 4};
        g_props[2][0x30] = 4, std::memcpy(&g_props[2][0x70], place, sizeof place), write(g_props[2], 0x7C, std::int16_t(-70)), write(g_props[2], 0x7E, std::int16_t(-164));
        CHECK(x3cef_screens_near(here, 1.5f, found, 2) == 1 && found[0] == 103 && !x3cef_screens_near(here, 0.5f, found, 2));
        g_states[2] = 0;
        CHECK(!x3cef_screens_near(here, 1.5f, found, 2));
        g_states[2] = 0x3FFFF;
        g_props[1][0x30] = 0;
        float at[6]{};
        CHECK(!x3cef_screen_fit(&first, at) && x3cef_screen_fit(leaning, at));
        CHECK(std::fabs(at[0]) < 0.001f && std::fabs(at[1] + 0.15f) < 0.001f && std::fabs(at[2] + 0.5f) < 0.001f && std::fabs(at[3] - 0.245f) < 0.001f && std::fabs(at[4] - 0.8f) < 0.001f && std::fabs(at[5] - 0.4123f) < 0.001f);
    }
    // Another mod's page may not come on it
    CHECK(x3cef_page("tester", "tester-ui/index.html", 0) && x3cef_send("screen", "{\"go\":\"https://x3cef-tester/index.html\"}"));
    CHECK(x3cef_send("screen", "{\"colour\":\"#123456\"}") && go_on([&] { return shown(0x123456); }));
    // What the mod says is for its own page, not for a web site the screen has gone to
    CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, X3CEF_NETWORK) && x3cef_screen_put("screen", &first, nullptr));
    // (a link that wants a window of its own opens on the screen itself)
    seen.clear();
    CHECK(x3cef_send("screen", ("{\"link\":\"http://127.0.0.1:" + std::to_string(port) + "/site\"}").c_str()) && go_on([&] { return !seen.empty(); }) && x3cef_focus("screen", 1, 1));
    CHECK(pointer(WM_MOUSEMOVE, -90, 20, 0));
    ULONGLONG clicked = 0; // again now and then: the site may not be there yet at the first
    CHECK(go_on([&] {
        if (GetTickCount64() - clicked > 500) {
            pointer(WM_LBUTTONDOWN, 0, 0, 0), pointer(WM_LBUTTONUP, 0, 0, 0);
            clicked = GetTickCount64();
        }
        return asked("/there");
    }) && x3cef_focus("screen", 0, 0));
    CHECK(x3cef_send("screen", "{\"colour\":\"#123456\"}"));
    const ULONGLONG told = GetTickCount64();
    CHECK(go_on([&] { return GetTickCount64() - told > 1500; }) && !asked("/told"));
    CHECK(x3cef_remove("screen") && g_targets.empty() && g_bound.empty() && g_released == g_requests && !x3cef_screen_draw("screen", 0, 0, 1, 1));

    for (bool* const wrong : {&g_nothing, &g_refuses}) { // the game makes no texture: said, and nothing drawn
        *wrong = true;
        CHECK(x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0) && x3cef_screen_put("screen", &first, nullptr));
        const ULONGLONG start = GetTickCount64();
        CHECK(go_on([&] { return GetTickCount64() - start > 1500; }) && g_sprites.empty() && !x3cef_screen_draw("screen", 0, 0, 1, 1));
        *wrong = false;
    }
    const std::uint16_t before = std::exchange(word(0x765F6AA), std::uint16_t(400)); // the game has none left: the shared one it is, once ours are used
    for (int i = 0; i < 20; ++i) {
        const float part[4] = {0, 0, 1, 1.0f - i * 0.01f};
        CHECK(i || x3cef_screen("screen", "screen-ui/index.html", kWidth, kHeight, 0));
        CHECK(x3cef_screen_put("screen", &first, part));
    }
    CHECK(g_targets.count(32767) && word(0x765F6A8) == 32732 && word(0x765F6AA) == 400);
    word(0x765F6AA) = before;
    CHECK(g_made > 2 && g_dropped == g_made); // the old ones went a second after
    std::puts("screens: all as wanted");
}
