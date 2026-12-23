// x3CEF.dll's own part: the interface other mods call (x3cef.h), the browser process and the messages to and from it.
#include "x3cef.hpp"

#include "x3console.h"

#include <algorithm>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

Shared* g_shared = nullptr;

namespace {

using Callback = void(__cdecl*)(unsigned long long call, const char* json, void* user);

struct Call {
    unsigned long long id;
    std::string name, body;
};

struct Mod {
    std::string folder, page; // UTF-8; the page is a file in the folder, or an address
    int flags = 0, z = 0;
    int screen = 0, width = 0, height = 0; // a screen in the world: its number and size
    bool keep_input = false, muted = false;
    std::map<std::string, std::pair<Callback, void*>> callbacks;
    std::deque<Call> calls; // waiting for x3cef_poll
};

struct Focus {
    std::string mod;
    bool keyboard, cursor;
};

std::wstring g_folder; // the DLL's, with the last backslash
std::mutex g_lock;     // for the three below
std::map<std::string, Mod> g_mods;
std::vector<Focus> g_focus; // the last has it

constexpr std::size_t kMostWaiting = 64u << 20; // bytes for a browser that does not read
std::mutex g_out_lock;                         // for the four below
std::condition_variable g_out_ready;
std::deque<std::string> g_out;
std::size_t g_out_size = 0;
bool g_gone = false; // the browser has ended too often: nothing is kept for it any more

std::wstring wide(std::string_view text)
{
    std::wstring out(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::string utf8(std::wstring_view text)
{
    std::string out(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

// With g_lock held: what is focused now goes to the browser and to the input hooks.
void apply_focus()
{
    const Focus none{}, &top = g_focus.empty() ? none : g_focus.back();
    // Only a change: Chromium loses keys typed while a page is focused, and mods may ask for focus on every tick.
    static std::string told = wire(Kind::focus, none.mod, none.keyboard, none.cursor);
    if (std::string now = wire(Kind::focus, top.mod, top.keyboard, top.cursor); now != told)
        to_browser(told = std::move(now));
    const auto mod = g_mods.find(top.mod);
    const Mod nobody{}, &to = mod == g_mods.end() ? nobody : mod->second;
    input_focus(top.keyboard, top.cursor, to.keep_input, to.screen, to.width, to.height);
}

// With g_lock held.
std::string page_message(const std::string& name, const Mod& mod) { return wire(Kind::page, name, mod.folder, mod.page, mod.flags, mod.z, mod.screen, mod.width, mod.height); }

// The mod of that name, once it has a page. With g_lock held.
Mod* find(const char* name)
{
    const auto found = name ? g_mods.find(name) : g_mods.end();
    return found == g_mods.end() || found->second.page.empty() ? nullptr : &found->second;
}

void write_all(HANDLE pipe)
{
    for (;;) {
        std::string next;
        {
            std::unique_lock held(g_out_lock);
            g_out_ready.wait(held, [] { return !g_out.empty(); });
            next = std::move(g_out.front());
            g_out.pop_front();
            g_out_size -= next.size();
        }
        DWORD written = 0;
        if (next.empty() || !WriteFile(pipe, next.data(), static_cast<DWORD>(next.size()), &written, nullptr))
            break; // empty: this browser is done with
    }
    CloseHandle(pipe);
}

void read_all(HANDLE pipe)
{
    auto read = [pipe](void* to, std::uint32_t size) {
        for (DWORD got = 0; size; size -= got, to = static_cast<char*>(to) + got)
            if (!ReadFile(pipe, to, size, &got, nullptr) || !got)
                return false;
        return true;
    };
    for (Message m; next_message(read, m);) {
        if (m.kind == Kind::cursor) {
            draw_cursor_shape(static_cast<int>(m.number(0)));
        } else if (m.kind == Kind::call) {
            std::lock_guard held(g_lock);
            if (Mod* const mod = find(m.text(0).c_str()))
                mod->calls.push_back({static_cast<unsigned long long>(m.number(2)), m.text(1), m.text(3)});
            else
                to_browser(wire(Kind::answer, m.number(2), 404, "{}"));
        }
    }
    CloseHandle(pipe);
}

struct Browser {
    HANDLE process = nullptr;
    std::thread reader, writer;
};

bool start_browser(Browser& browser, const LUID& card)
{
    const std::wstring folder = g_folder + L"x3CEF\\", exe = folder + L"x3cef-browser.exe";
    HANDLE its_in = nullptr, our_out = nullptr, our_in = nullptr, its_out = nullptr;
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    if (!CreatePipe(&its_in, &our_out, &inherit, 1 << 20) || !CreatePipe(&our_in, &its_out, &inherit, 1 << 20)) {
        say("no pipes for the browser: Windows error %lu", GetLastError());
        return false;
    }
    SetHandleInformation(our_out, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(our_in, HANDLE_FLAG_INHERIT, 0);

    const bool tools = GetPrivateProfileIntW(L"x3cef", L"devtools", 0, (g_folder + L"x3cef.ini").c_str()) != 0;
    wchar_t options[256];
    std::swprintf(options, 256, L" --game=%lu --luid=%ld,%lu --in=%llu --out=%llu%ls", GetCurrentProcessId(), card.HighPart, card.LowPart, reinterpret_cast<std::uintptr_t>(its_in),
                  reinterpret_cast<std::uintptr_t>(its_out), tools ? L" --devtools" : L"");
    std::wstring line = L"\"" + exe + L"\"" + options;
    // The job ends the browser and its helpers with the game, however the game ends.
    static const HANDLE job = [] {
        const HANDLE made = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limit, sizeof limit);
        return made;
    }();
    // It inherits its two pipe ends and nothing else of the game's.
    HANDLE its[] = {its_in, its_out};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> room(size);
    STARTUPINFOEXW how{};
    how.StartupInfo.cb = sizeof how;
    how.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    PROCESS_INFORMATION what{};
    const bool started = InitializeProcThreadAttributeList(how.lpAttributeList, 1, 0, &size) &&
                         UpdateProcThreadAttribute(how.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, its, sizeof its, nullptr, nullptr) &&
                         CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, folder.c_str(), &how.StartupInfo, &what);
    const DWORD error = GetLastError();
    CloseHandle(its_in);
    CloseHandle(its_out);
    if (!started) {
        say("the browser did not start: Windows error %lu (%s)", error, utf8(exe).c_str());
        CloseHandle(our_in);
        CloseHandle(our_out);
        return false;
    }
    AssignProcessToJobObject(job, what.hProcess);
    ResumeThread(what.hThread);
    CloseHandle(what.hThread);
    say("browser started, process %lu%s", what.dwProcessId, tools ? "; developer tools at http://localhost:13172" : "");
    browser.process = what.hProcess;
    browser.reader = std::thread(read_all, our_in);
    browser.writer = std::thread(write_all, our_out);
    return true;
}

// The browser has ended: what waits for it is dropped, and the next one is told of every page again.
void clean_up(Browser& browser)
{
    CloseHandle(browser.process);
    browser.process = nullptr;
    {
        std::lock_guard held(g_out_lock);
        g_out.clear();
        g_out.emplace_back(); // ends the writer
        g_out_size = 0;
    }
    g_out_ready.notify_one();
    browser.writer.join();
    browser.reader.join();
    draw_browser_gone();
    std::lock_guard held(g_lock);
    for (auto& [name, mod] : g_mods) {
        mod.calls.clear();
        if (!mod.page.empty())
            to_browser(page_message(name, mod));
            if (mod.muted)
                to_browser(wire(Kind::mute, name, 1));
    }
    g_focus.clear(); // a page that starts afresh does not know it was open
    apply_focus();
}

void cmd_pages(const char*, void*)
{
    std::lock_guard held(g_lock);
    for (const auto& [name, mod] : g_mods) {
        const bool focused = std::any_of(g_focus.begin(), g_focus.end(), [&](const Focus& f) { return f.mod == name; });
        x3console_print("x3cef", (name + ": " + (mod.page.empty() ? "no page" : mod.page) + (mod.flags & kNetwork ? ", network" : "") + (focused ? ", focused" : "")).c_str());
    }
    if (g_mods.empty())
        x3console_print("x3cef", "no mod has a page");
}

void cmd_devtools(const char*, void*) { to_browser(wire(Kind::devtools)); }
void cmd_reload(const char* args, void*) { to_browser(wire(Kind::reload, std::string(args))); }
void cmd_unfocus(const char*, void*)
{
    std::lock_guard held(g_lock);
    g_focus.clear();
    apply_focus();
}

void work()
{
    DeleteFileW((g_folder + L"x3cef.log").c_str());
    const HANDLE block = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), shared_name(GetCurrentProcessId(), L"block").c_str());
    g_shared = block ? static_cast<Shared*>(MapViewOfFile(block, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared))) : nullptr;
    if (!g_shared) {
        say("no shared memory: Windows error %lu", GetLastError());
        return;
    }
    g_shared->magic = kMagic;
    say(draw_start() ? "x3CEF " X3CEF_VERSION " loaded" : "the making of swap chains could not be hooked: no page will show");
    input_start();

    Browser browser;
    int starts = 0;
    bool commands = false;
    for (ULONGLONG reported = GetTickCount64();; Sleep(50)) {
        if (!commands)
            commands = x3console_register("x3cef_pages", "", "lists the mods' web pages", &cmd_pages, nullptr) &&
                       x3console_register("x3cef_reload", "[mod]", "loads a mod's page again, or all of them", &cmd_reload, nullptr) &&
                       x3console_register("x3cef_unfocus", "", "gives keyboard and mouse back to the game", &cmd_unfocus, nullptr) &&
                       x3console_register("nui_devtools", "", "opens Chromium's developer tools in a window", &cmd_devtools, nullptr);
        if (browser.process && WaitForSingleObject(browser.process, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(browser.process, &code);
            say("the browser ended (code %lu)%s", code, starts < 3 ? "" : "; not started again");
            clean_up(browser);
            if (starts >= 3) {
                std::lock_guard held(g_out_lock);
                g_gone = true;
                g_out.clear();
                g_out_size = 0;
            }
        }
        LUID card{};
        const bool wanted = [] {
            std::lock_guard held(g_lock);
            return std::any_of(g_mods.begin(), g_mods.end(), [](const auto& mod) { return !mod.second.page.empty(); });
        }();
        if (!browser.process && wanted && starts < 3 && draw_card(card) && g_shared->width) { // no page, no browser
            ++starts;
            start_browser(browser, card);
        }
        draw_follow();
        if (const ULONGLONG now = GetTickCount64(); now - reported >= 60000) {
            draw_report(static_cast<double>(now - reported) / 1000);
            reported = now;
        }
    }
}

} // namespace

void say(const char* format, ...)
{
    static std::mutex lock;
    std::lock_guard held(lock);
    FILE* file = nullptr;
    if (_wfopen_s(&file, (g_folder + L"x3cef.log").c_str(), L"a") || !file)
        return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    std::fprintf(file, "%02d:%02d:%02d.%03d ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    va_list arguments;
    va_start(arguments, format);
    std::vfprintf(file, format, arguments);
    va_end(arguments);
    std::fputc('\n', file);
    std::fclose(file);
}

void leave_screen()
{
    std::lock_guard held(g_lock);
    if (g_focus.empty() || !g_mods[g_focus.back().mod].screen)
        return;
    g_focus.pop_back();
    apply_focus();
}

void to_browser(std::string message)
{
    {
        std::lock_guard held(g_out_lock);
        if (g_gone || g_out_size + message.size() > kMostWaiting)
            return;
        // Only the mouse's last place matters to a browser that is behind.
        if (message[4] == static_cast<char>(Kind::move) && !g_out.empty() && g_out.back().size() > 4 && g_out.back()[4] == message[4]) {
            g_out_size -= g_out.back().size();
            g_out.pop_back();
        }
        g_out_size += message.size();
        g_out.push_back(std::move(message));
    }
    g_out_ready.notify_one();
}

// What x3cef.h calls. Their meaning is written there.
#define EXPORT extern "C" __declspec(dllexport)

static int add_page(HMODULE caller, const char* name, const char* path, int flags, int width, int height)
{
    if (!name || !path || !good_name(name)) {
        say("a page was refused: \"%s\" is no name for a mod (lower case letters, digits, - and _)", name ? name : "");
        return 0;
    }
    std::string page = path, folder;
    if (page.starts_with("http://") || page.starts_with("https://")) {
        if (!(flags & kNetwork)) {
            say("%s: its page %s needs X3CEF_NETWORK", name, path);
            return 0;
        }
    } else {
        wchar_t own[MAX_PATH]{}, whole[MAX_PATH]{}, *file = nullptr;
        GetModuleFileNameW(caller, own, MAX_PATH);
        const std::wstring beside(own, std::wstring_view(own).find_last_of(L'\\') + 1);
        if (!GetFullPathNameW((beside + wide(page)).c_str(), MAX_PATH, whole, &file) || !file || GetFileAttributesW(whole) == INVALID_FILE_ATTRIBUTES) {
            say("%s: its page is not there: %s", name, utf8(beside + wide(page)).c_str());
            return 0;
        }
        page = utf8(file);
        folder = utf8(std::wstring_view(whole, static_cast<std::size_t>(file - whole)));
        if (folder == utf8(g_folder) || folder == utf8(beside)) { // or every mod's files and logs would be the page's
            say("%s: its page must be in a folder of its own, not beside the DLL: %s", name, path);
            return 0;
        }
    }
    const int screen = width ? screen_make(name, width, height) : 0;
    if (width && !screen)
        return 0;
    if (!width)
        screen_remove(name);
    std::lock_guard held(g_lock);
    Mod& mod = g_mods[name];
    mod.folder = folder;
    mod.page = page;
    mod.flags = flags;
    mod.screen = screen;
    mod.width = width;
    mod.height = height;
    if (screen && std::erase_if(g_focus, [&](const Focus& f) { return f.mod == name; }))
        apply_focus();
    to_browser(page_message(name, mod));
    if (mod.muted)
        to_browser(wire(Kind::mute, std::string(name), 1));
    say("%s: %s %s%s%s", name, screen ? "screen" : "page", folder.c_str(), page.c_str(), flags & kNetwork ? ", with network" : "");
    return 1;
}

EXPORT int __cdecl x3cef_page_(HMODULE caller, const char* name, const char* path, int flags) { return add_page(caller, name, path, flags, 0, 0); }

EXPORT int __cdecl x3cef_screen_(HMODULE caller, const char* name, const char* path, int width, int height, int flags)
{
    if (width < kScreenLeast || width > kScreenMost || height < kScreenLeast || height > kScreenMost) {
        say("%s: a screen of %d x %d was refused: %d to %d", name ? name : "", width, height, kScreenLeast, kScreenMost);
        return 0;
    }
    return screens_start() ? add_page(caller, name, path, flags, width, height) : 0;
}

EXPORT int __cdecl x3cef_remove(const char* name)
{
    if (name)
        screen_remove(name);
    std::lock_guard held(g_lock);
    if (!name || !g_mods.erase(name))
        return 0;
    to_browser(wire(Kind::remove, std::string(name)));
    if (std::erase_if(g_focus, [&](const Focus& f) { return f.mod == name; }))
        apply_focus();
    return 1;
}

EXPORT int __cdecl x3cef_send(const char* name, const char* json)
{
    std::lock_guard held(g_lock);
    if (!json || !find(name))
        return 0;
    to_browser(wire(Kind::message, std::string(name), std::string(json)));
    return 1;
}

EXPORT int __cdecl x3cef_on(const char* name, const char* callback, Callback fn, void* user)
{
    std::lock_guard held(g_lock);
    if (!name || !callback || !fn || !good_name(name))
        return 0;
    g_mods[name].callbacks[callback] = {fn, user};
    return 1;
}

EXPORT int __cdecl x3cef_reply(unsigned long long call, const char* json)
{
    to_browser(wire(Kind::answer, call, 200, std::string(json ? json : "{}")));
    return 1;
}

EXPORT int __cdecl x3cef_poll(const char* name)
{
    screen_tick(name);
    for (int ran = 0;; ++ran) {
        Call call;
        std::pair<Callback, void*> to{};
        {
            std::lock_guard held(g_lock);
            Mod* const mod = find(name);
            if (!mod || mod->calls.empty() || ran == 1000) // the rest next time
                return ran;
            call = std::move(mod->calls.front());
            mod->calls.pop_front();
            if (const auto found = mod->callbacks.find(call.name); found != mod->callbacks.end())
                to = found->second;
        }
        if (to.first) {
            to.first(call.id, call.body.c_str(), to.second);
        } else {
            say("%s: the page called \"%s\", which the mod has not named with x3cef_on", name, call.name.c_str());
            to_browser(wire(Kind::answer, call.id, 404, "{}"));
        }
    }
}

EXPORT int __cdecl x3cef_focus(const char* name, int keyboard, int cursor)
{
    std::lock_guard held(g_lock);
    if (!find(name))
        return 0;
    std::erase_if(g_focus, [&](const Focus& f) { return f.mod == name; });
    if (keyboard || cursor)
        g_focus.push_back({name, keyboard != 0, cursor != 0});
    apply_focus();
    return 1;
}

EXPORT int __cdecl x3cef_keep_input(const char* name, int on)
{
    std::lock_guard held(g_lock);
    Mod* const mod = find(name);
    if (!mod)
        return 0;
    mod->keep_input = on != 0;
    apply_focus();
    return 1;
}

EXPORT int __cdecl x3cef_focused(const char* name)
{
    std::lock_guard held(g_lock);
    if (g_focus.empty() || (name && g_focus.back().mod != name))
        return 0;
    return (g_focus.back().keyboard ? 1 : 0) | (g_focus.back().cursor ? 2 : 0);
}

EXPORT int __cdecl x3cef_cursor(int* x, int* y)
{
    float at_x = 0, at_y = 0;
    if (!input_cursor(at_x, at_y))
        return 0;
    if (x)
        *x = static_cast<int>(at_x);
    if (y)
        *y = static_cast<int>(at_y);
    return 1;
}

EXPORT int __cdecl x3cef_zindex(const char* name, int z)
{
    std::lock_guard held(g_lock);
    Mod* const mod = find(name);
    if (!mod)
        return 0;
    mod->z = z;
    to_browser(wire(Kind::order, std::string(name), z));
    return 1;
}

EXPORT int __cdecl x3cef_screen_mute(const char* name, int on)
{
    std::lock_guard held(g_lock);
    Mod* const mod = find(name);
    if (!mod || !mod->screen)
        return 0;
    if (mod->muted != (on != 0)) {
        mod->muted = on != 0;
        to_browser(wire(Kind::mute, std::string(name), mod->muted));
    }
    return 1;
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(self, path, MAX_PATH);
        g_folder = path;
        g_folder.resize(g_folder.find_last_of(L'\\') + 1);
        DisableThreadLibraryCalls(self);
        if (const HANDLE thread = CreateThread(nullptr, 0, [](void*) -> DWORD { work(); return 0; }, nullptr, 0, nullptr))
            CloseHandle(thread);
    }
    return TRUE;
}
