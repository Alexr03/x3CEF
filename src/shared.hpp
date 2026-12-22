// What x3CEF.dll (in the game) and the browser process share: one mapped block, by name the page's textures
// and a fence, and the messages on the two pipes between them. The browser writes pictures, the game reads
// them; neither ever waits for the other.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

constexpr std::uint32_t kMagic = 0x32463358; // "X3F2": change it when the layout below changes
constexpr int kSlots = 5;                     // one newest, one being drawn, up to three the GPU may still read

struct Shared {
    std::atomic<std::uint32_t> magic;
    std::atomic<std::uint32_t> width, height; // the game's, written by the game
    std::atomic<std::uint32_t> latest;        // generation << 8 | slot of the newest picture; 0: none yet
    std::atomic<std::uint32_t> held;          // a bit per slot the game may be reading
    std::atomic<std::uint64_t> ready[kSlots]; // the fence's value when the slot's picture is whole
    std::atomic<std::uint64_t> paints, dropped;
};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// A page on a screen in the world: painted into ordinary memory, in the order the game keeps the texture's pixels.
// The block, then from kScreenHead on: for each pixel its place in the texture (4 bytes), and three pictures.
struct ScreenBlock {
    std::atomic<std::uint32_t> ordered; // the game's side has filled in the order, `size` and `swapped`
    std::atomic<std::uint32_t> latest;  // count << 2 | picture; 0: none yet
    std::atomic<std::uint32_t> held;    // 1 + the picture the game is reading, or 0
    std::uint32_t size, swapped;        // the texture's bytes; whether red comes first in it
};
constexpr std::size_t kScreenHead = 4096;
constexpr int kScreenLeast = 16, kScreenMost = 2048;
inline std::uint32_t screen_bytes(int width, int height) { return static_cast<std::uint32_t>(((width + 127) & ~127) * ((height + 127) & ~127) * 4); } // tiles fill whole blocks
inline std::size_t screen_block_bytes(int width, int height) { return kScreenHead + static_cast<std::size_t>(width) * height * 4 + 3 * static_cast<std::size_t>(screen_bytes(width, height)); }
inline std::uint32_t* screen_order(ScreenBlock* block) { return reinterpret_cast<std::uint32_t*>(reinterpret_cast<char*>(block) + kScreenHead); }
inline unsigned char* screen_picture(ScreenBlock* block, int width, int height, std::uint32_t picture)
{
    return reinterpret_cast<unsigned char*>(screen_order(block)) + static_cast<std::size_t>(width) * height * 4 + static_cast<std::size_t>(picture) * screen_bytes(width, height);
}

// "Local\x3cef-<game's process>-<what>". A generation of textures has one size; a new size makes a new one.
inline std::wstring shared_name(unsigned long game, const wchar_t* what, unsigned generation = 0, int slot = 0)
{
    wchar_t text[96];
    std::swprintf(text, 96, L"Local\\x3cef-%lu-%ls-%u-%d", game, what, generation, slot);
    return text;
}

// A message is its kind and its fields. On the pipe: the length of the rest (4 bytes), the kind, then each
// field with its length before it. Numbers are written out as text.
enum class Kind : char {
    // to the browser
    page = 'P',     // mod, folder, file or address, flags, z; for a screen in the world its number, width, height
    remove = 'R',   // mod
    order = 'Z',    // mod, z; for a screen: its texture is there
    message = 'M',  // mod, JSON
    answer = 'A',   // call, status, JSON
    focus = 'F',    // mod or "", keyboard, cursor
    key = 'K',      // CEF's type, virtual key, native code, modifiers, character
    move = 'V',     // x, y, modifiers
    leave = 'E',    //
    click = 'B',    // x, y, modifiers, button, up, count
    wheel = 'W',    // x, y, modifiers, across, down
    devtools = 'D', //
    reload = 'L',   // mod, or "" for all
    // to the game
    call = 'C',   // mod, name, call, body
    cursor = 'S', // Shape
};

// The page's mouse cursor, in the order the game's side keeps its pictures.
enum class Shape { arrow, hand, text, cross, wait, help, across, down, fall, rise, move, no, count, none = count };

enum PageFlags { kNetwork = 1 }; // as X3CEF_NETWORK in x3cef.h

constexpr std::uint32_t kLongest = 64u << 20; // a message longer than this is taken for a broken pipe

inline std::string field(std::string_view text) { return std::string(text); }
template <class N>
    requires std::is_arithmetic_v<N> || std::is_enum_v<N>
std::string field(N number)
{
    return std::to_string(static_cast<long long>(number));
}

template <class... F>
std::string wire(Kind kind, const F&... fields)
{
    std::string out(4, '\0');
    out += static_cast<char>(kind);
    auto add = [&](const std::string& text) {
        const auto length = static_cast<std::uint32_t>(text.size());
        out.append(reinterpret_cast<const char*>(&length), 4);
        out += text;
    };
    (add(field(fields)), ...);
    const auto length = static_cast<std::uint32_t>(out.size() - 4);
    std::memcpy(out.data(), &length, 4);
    return out;
}

struct Message {
    Kind kind{};
    std::vector<std::string> fields;
    const std::string& text(std::size_t i) const
    {
        static const std::string none;
        return i < fields.size() ? fields[i] : none;
    }
    long long number(std::size_t i) const { return std::strtoll(text(i).c_str(), nullptr, 10); }
};

// Reads one message with read(buffer, size), which gives false at the end of the pipe.
template <class Read>
bool next_message(Read read, Message& out)
{
    std::uint32_t length = 0;
    if (!read(&length, 4) || !length || length > kLongest)
        return false;
    std::string body(length, '\0');
    if (!read(body.data(), length))
        return false;
    out.kind = static_cast<Kind>(body[0]);
    out.fields.clear();
    for (std::size_t at = 1; at < body.size();) {
        std::uint32_t size = 0;
        if (body.size() - at < 4)
            return false;
        std::memcpy(&size, body.data() + at, 4);
        at += 4;
        if (size > body.size() - at)
            return false;
        out.fields.push_back(body.substr(at, size));
        at += size;
    }
    return true;
}

// A mod's name is part of its pages' addresses, so it is lower case letters, digits, - and _ only.
inline bool good_name(std::string_view name)
{
    if (name.empty() || name.size() > 48 || name == "x3cef" || name == "localhost" || name.starts_with("x3cef-") || name.starts_with("cfx-nui-"))
        return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    return true;
}
