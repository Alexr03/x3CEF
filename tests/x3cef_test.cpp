// x3cef_test sdr|hdr10|api|tools|example|screens: x3CEF as a mod and the game see it, without the game (game.hpp).
//   sdr, hdr10   the page is in the presented frames, see-through where it is, with the colours expected of the
//                format, and follows a resize. With a number of seconds it goes on at 3440x1440 for that long.
//   api          addresses, callbacks, what pages may not do, focus, keys, mouse, cursor, lists, a killed browser
//   tools        the developer tools, loading edited files again and, with x3Console.dll in mods, its commands
//   screens      pages on screens in the world, with a stand-in for the game's functions they call (screens.hpp)
//   example      the example mod: opened, typed into, answered by its DLL, closed with Esc
// The folder must be laid out as the build does it: this program, tester-ui, other-ui, and mods\x3CEF.dll.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "game.hpp"
#include "screens.hpp"

#include "x3cef.h"
#include "x3console.h"

#include <iphlpapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>

static std::string g_results, g_state, g_net;
static int g_loaded = 0;
static x3cef_call g_late = 0;
static ULONGLONG g_late_at = 0;
static DWORD g_poll_thread = 0;

static void on_echo(x3cef_call call, const char* json, void* user)
{
    CHECK(user == &g_late && GetCurrentThreadId() == g_poll_thread);
    x3cef_reply(call, json);
}
static void on_late(x3cef_call call, const char*, void*) { g_late = call, g_late_at = GetTickCount64(); }
static void on_results(x3cef_call call, const char* json, void*) { g_results = json, x3cef_reply(call, NULL); }
static void on_state(x3cef_call call, const char* json, void*) { g_state = json, x3cef_reply(call, NULL); }
static void on_loaded(x3cef_call call, const char*, void*) { ++g_loaded, x3cef_reply(call, NULL); }
static void on_net(x3cef_call call, const char* json, void*) { g_net = json, x3cef_reply(call, NULL); }

static void name_callbacks()
{
    x3cef_on("tester", "echo", &on_echo, &g_late);
    x3cef_on("tester", "late", &on_late, nullptr);
    x3cef_on("tester", "results", &on_results, nullptr);
    x3cef_on("tester", "state", &on_state, nullptr);
    x3cef_on("tester", "loaded", &on_loaded, nullptr);
    x3cef_on("other", "net", &on_net, nullptr);
}

// The game goes on, ticks included, until something is so. False after that many seconds.
static bool until(const std::function<bool()>& so, int seconds = 15)
{
    g_poll_thread = GetCurrentThreadId();
    for (const ULONGLONG start = GetTickCount64(); GetTickCount64() - start < static_cast<ULONGLONG>(seconds) * 1000; Sleep(4)) {
        frame(false);
        x3cef_poll("tester");
        x3cef_poll("other");
        if (g_late && GetTickCount64() - g_late_at > 150) {
            std::thread([call = g_late] { x3cef_reply(call, "{\"late\":true}"); }).join();
            g_late = 0;
        }
        if (so())
            return true;
    }
    return false;
}

static void go_on(int ms)
{
    const ULONGLONG start = GetTickCount64();
    until([&] { return GetTickCount64() - start > static_cast<ULONGLONG>(ms); }, ms / 1000 + 1);
}

static const std::string& state()
{
    static int n = 0;
    const std::string mark = "\"n\":" + std::to_string(++n) + ",";
    CHECK(x3cef_send("tester", ("{\"action\":\"state\"," + mark.substr(0, mark.size() - 1) + "}").c_str()));
    CHECK(until([&] { return g_state.find(mark) != g_state.npos; }));
    return g_state;
}
// Keys, clicks and messages reach a page by different ways, so a message can be there before an earlier key.
static bool state_has(const char* what)
{
    int asked = 0;
    if (until([&] { return ++asked, state().find(what) != std::string::npos; }, 2)) {
        if (asked > 1)
            std::printf("%s was there at question %d\n", what, asked);
        return true;
    }
    std::printf("wanted %s in %s\n", what, g_state.c_str());
    return false;
}

static int count_keys(const char* name)
{
    int seen = 0;
    const std::string text = state();
    for (std::size_t at = text.find(name); at != text.npos; at = text.find(name, at + 1))
        ++seen;
    return seen;
}

// A web server that only remembers what it was asked for.
static std::mutex g_asked_lock;
static std::set<std::string> g_asked;
static int listen_here()
{
    WSADATA data;
    CHECK(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const SOCKET door = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(door, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0 && listen(door, 16) == 0);
    int size = sizeof at;
    getsockname(door, reinterpret_cast<sockaddr*>(&at), &size);
    const SOCKET quic = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(bind(quic, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0);
    std::thread([quic] {
        char text[2048];
        while (recv(quic, text, sizeof text, 0) > 0) {
            std::lock_guard held(g_asked_lock);
            g_asked.insert("something by UDP");
        }
    }).detach();
    std::thread([door] {
        for (SOCKET s; (s = accept(door, nullptr, nullptr)) != INVALID_SOCKET;) {
            char text[2048]{};
            recv(s, text, sizeof text - 1, 0);
            const std::string line(text, std::strcspn(text, "\r\n"));
            {
                std::lock_guard held(g_asked_lock);
                g_asked.insert(line);
            }
            // A web site that a screen may go to, and that passes on what it is told
            const std::string page = line.starts_with("GET /site ") ? "<script>addEventListener('message', () => fetch('/told')); fetch('/there')</script>" : "hi";
            const std::string answer = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + std::to_string(page.size()) + "\r\nConnection: close\r\n\r\n" + page;
            send(s, answer.data(), static_cast<int>(answer.size()), 0);
            closesocket(s);
        }
    }).detach();
    return ntohs(at.sin_port);
}

static std::vector<DWORD> browsers()
{
    std::vector<DWORD> out;
    std::set<DWORD> family{GetCurrentProcessId()};
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    for (int round = 0; round < 3; ++round) {
        PROCESSENTRY32W p{sizeof p};
        for (BOOL more = Process32FirstW(all, &p); more; more = Process32NextW(all, &p))
            if (family.count(p.th32ParentProcessID) && !wcscmp(p.szExeFile, L"x3cef-browser.exe") && family.insert(p.th32ProcessID).second)
                out.push_back(p.th32ProcessID);
    }
    CloseHandle(all);
    return out; // the browser first, then its helpers
}

// Connections of the browser's to anywhere but this PC. There may be none without X3CEF_NETWORK, Chromium's own included.
static void check_offline()
{
    const std::vector<DWORD> ids = browsers();
    auto ours = [&](DWORD id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); };
    alignas(8) static char room[1 << 20];
    DWORD size = sizeof room;
    CHECK(GetExtendedTcpTable(room, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR);
    const auto* four = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(room);
    for (DWORD i = 0; i < four->dwNumEntries; ++i) {
        const auto& row = four->table[i];
        const auto* to = reinterpret_cast<const BYTE*>(&row.dwRemoteAddr);
        if (ours(row.dwOwningPid) && row.dwState != MIB_TCP_STATE_LISTEN && to[0] != 127) {
            std::printf("the browser connected to %d.%d.%d.%d:%d\n", to[0], to[1], to[2], to[3], ntohs(static_cast<u_short>(row.dwRemotePort)));
            CHECK(!"offline");
        }
    }
    size = sizeof room;
    CHECK(GetExtendedTcpTable(room, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR);
    const auto* six = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(room);
    for (DWORD i = 0; i < six->dwNumEntries; ++i) {
        const auto& row = six->table[i];
        CHECK(!ours(row.dwOwningPid) || row.dwState == MIB_TCP_STATE_LISTEN || IN6_IS_ADDR_LOOPBACK(reinterpret_cast<const IN6_ADDR*>(row.ucRemoteAddr)));
    }
}

// Processes with Windows' lowest trust, which only Chromium's sandbox gives.
static int untrusted()
{
    int count = 0;
    for (const DWORD id : browsers()) {
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
        HANDLE token = nullptr;
        if (process && OpenProcessToken(process, TOKEN_QUERY, &token)) {
            alignas(TOKEN_MANDATORY_LABEL) char room[256];
            DWORD size = 0;
            if (GetTokenInformation(token, TokenIntegrityLevel, room, sizeof room, &size)) {
                const PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(room)->Label.Sid;
                count += *GetSidSubAuthority(sid, static_cast<DWORD>(*GetSidSubAuthorityCount(sid) - 1)) == SECURITY_MANDATORY_UNTRUSTED_RID;
            }
            CloseHandle(token);
        }
        if (process)
            CloseHandle(process);
    }
    return count;
}

using Input = int(__cdecl*)(UINT, const void*);
static Input g_input;

static int key(int vk, bool up, int scan = 0)
{
    KBDLLHOOKSTRUCT k{};
    k.vkCode = static_cast<DWORD>(vk);
    k.scanCode = scan ? static_cast<DWORD>(scan) : MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    k.flags = up ? LLKHF_UP : 0;
    return g_input(up ? WM_KEYUP : WM_KEYDOWN, &k);
}
static int tap(int vk) { return key(vk, false) + key(vk, true); }
static int pointer(UINT message, int dx = 0, int dy = 0, int data = 0)
{
    MSLLHOOKSTRUCT m{};
    m.pt = {dx, dy}; // under test the system's cursor counts as being at 0, 0
    m.mouseData = static_cast<DWORD>(data) << 16;
    m.time = GetTickCount();
    return g_input(message, &m);
}
static void point_at(int x, int y)
{
    int now_x, now_y;
    CHECK(x3cef_cursor(&now_x, &now_y));
    pointer(WM_MOUSEMOVE, x - now_x, y - now_y);
    CHECK(x3cef_cursor(&now_x, &now_y) && now_x == x && now_y == y);
}

static bool blue_seen(const Picture& p)
{
    std::array<float, 3> half{};
    const std::array<float, 3> solid = blue(), game = {0.5f, 0, 0};
    for (int i = 0; i < 3; ++i)
        half[i] = (solid[i] + game[i]) / 2;
    // y 44 to 76 is the half patch: right only when the page has the frame's own size, not stretched.
    return near_to(p.at(20, 20), solid) && near_to(p.at(20, 44), half) && near_to(p.at(20, 76), half) && near_to(p.at(20, 84), game) && near_to(p.at(p.width - 5, 5), game);
}

static Picture until_page(int width, int height)
{
    Picture p;
    const ULONGLONG start = GetTickCount64();
    const bool seen = until([&] {
        p = frame(true);
        CHECK(p.width == width && p.height == height);
        return blue_seen(p);
    }, 25);
    if (!seen)
        for (int y : {20, 44, 76, 84})
            std::printf("at 20,%d: %.3f %.3f %.3f\n", y, p.at(20, y)[0], p.at(20, y)[1], p.at(20, y)[2]);
    CHECK(seen);
    std::printf("page seen at %dx%d after %llu ms\n", width, height, GetTickCount64() - start);
    return p;
}

static void drawing(const char* name, int seconds)
{
    CHECK(x3cef_page("tester", "tester-ui/index.html", 0));
    save(until_page(1280, 720), name);
    resize_game(1600, 900);
    until_page(1600, 900);
    for (int i = 0; i < 600; ++i) // long enough for a slot that is never handed back to stop the page
        frame(false);
    for (int i = 0; i < 100; ++i) { // Chromium's own calls come in its first seconds
        check_offline();
        go_on(50);
    }
    resize_game(1280, 720);
    until_page(1280, 720);
    if (seconds) {
        resize_game(3440, 1440);
        until_page(3440, 1440);
        for (int i = 0; i < seconds * 4; ++i) {
            check_offline();
            go_on(250);
        }
    }
}

static LRESULT CALLBACK count_raw(HWND window, UINT message, WPARAM w, LPARAM l)
{
    if (message == WM_INPUT)
        ++*reinterpret_cast<std::atomic<int>*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return DefWindowProcW(window, message, w, l);
}

static void api()
{
    // What must be refused
    CHECK(!x3cef_page("Tester", "tester-ui/index.html", 0) && !x3cef_page("a.b", "tester-ui/index.html", 0) && !x3cef_page("x3cef", "tester-ui/index.html", 0));
    CHECK(!x3cef_page("tester", "tester-ui/none.html", 0) && !x3cef_page("tester", "http://localhost/", 0));
    CHECK(!x3cef_page("tester", "outside.txt", 0)); // beside the DLL itself
    CHECK(!x3cef_send("tester", "{}") && !x3cef_focus("tester", 1, 1) && !x3cef_remove("nobody"));
    go_on(300);
    CHECK(browsers().empty()); // no page, no browser

    const int port = listen_here();
    CHECK(x3cef_page("tester", "tester-ui/index.html", 0) && x3cef_page("other", "other-ui/index.html", X3CEF_NETWORK));
    CHECK(x3cef_send("tester", ("{\"action\":\"checks\",\"port\":" + std::to_string(port) + "}").c_str())); // before the page is there
    CHECK(until([] { return !g_results.empty(); }, 25));
    std::string wrong = g_results;
    std::printf("in the page: %s\n", g_results.c_str());
    CHECK(wrong.find("WRONG") == wrong.npos && wrong.find("host is out of reach") != wrong.npos);
    x3cef_send("other", ("{\"port\":" + std::to_string(port) + "}").c_str());
    CHECK(until([] { return !g_net.empty(); }));
    {
        std::lock_guard held(g_asked_lock);
        for (const std::string& line : g_asked)
            std::printf("the server was asked: %s\n", line.c_str());
        CHECK(g_net == "\"reached\"" && g_asked.size() == 1 && g_asked.begin()->find("/loud") != std::string::npos); // the page with the network, and it alone
    }
    std::printf("sandboxed processes: %d of %zu\n", untrusted(), browsers().size());
    CHECK(untrusted() >= 1);

    // Keyboard
    CHECK(g_input && tap('W') == 0); // no focus: the game's
    CHECK(key('W', false) == 0);     // held as the page opens
    CHECK(x3cef_focus("tester", 1, 1) && x3cef_focused("tester") == 3 && x3cef_focused("other") == 0 && x3cef_focused(NULL) == 3);
    CHECK(key('W', true) == 0); // the game must see that release
    go_on(100); // a page can be clicked once a frame with it in front has been painted
    point_at(200, 120);
    CHECK(pointer(WM_LBUTTONDOWN) == 1 && pointer(WM_LBUTTONUP) == 1);
    go_on(200);
    for (int vk : {int{'A'}, int{'B'}, VK_SPACE})
        CHECK(tap(vk) == 2);
    CHECK(key(VK_LSHIFT, false) == 0 && tap('C') == 2 && key(VK_LSHIFT, true) == 0); // modifiers go on to the game
    CHECK(tap('X') == 2 && tap(VK_BACK) == 2);
    CHECK(key(VK_LMENU, false) == 0 && tap(VK_TAB) == 0 && key(VK_LMENU, true) == 0); // Alt+Tab is Windows'
    CHECK(state_has("\"text\":\"ab C\"") && state_has("\"KeyA\"") && state_has("\"focus\":true"));

    // Mouse
    point_at(150, 220);
    for (int i = 0; i < 2; ++i)
        CHECK(pointer(WM_LBUTTONDOWN) == 1 && pointer(WM_LBUTTONUP) == 1);
    CHECK(state_has("\"clicks\":2") && state_has("\"doubles\":1"));
    point_at(700, 150);
    CHECK(pointer(WM_MOUSEWHEEL, 0, 0, -120) == 1);
    CHECK(until([] { return state().find("\"scrolled\":0,") == std::string::npos; }, 3));

    // The cursor is in the frame, and gone with the focus
    point_at(900, 500);
    go_on(200);
    Picture p = frame(true);
    save(p, "frame-cursor.ppm");
    int drawn = 0;
    for (int y = 495; y < 540; ++y)
        for (int x = 895; x < 940; ++x)
            drawn += !near_to(p.at(x, y), {0.5f, 0, 0});
    std::printf("cursor pixels: %d\n", drawn);
    CHECK(drawn > 50);

    // A <select>'s list is a picture of its own: below the box it is white while open
    CHECK(near_to(p.at(480, 270), {0.5f, 0, 0}));
    point_at(400, 220);
    CHECK(pointer(WM_LBUTTONDOWN) == 1 && pointer(WM_LBUTTONUP) == 1);
    CHECK(until([&] { p = frame(true); return p.at(480, 280)[1] > 0.8f; }, 5));
    save(p, "frame-list.ppm");
    tap(VK_ESCAPE);
    CHECK(until([&] { p = frame(true); return near_to(p.at(480, 280), {0.5f, 0, 0}); }, 5));

    // Raw mouse messages, which the runner reads on a window of its own, stop reaching it, and come back
    std::atomic<int> raw{0};
    std::atomic<HWND> sink{nullptr};
    std::thread([&] {
        WNDCLASSW type{};
        type.lpfnWndProc = &count_raw;
        type.lpszClassName = L"VodkaRawMouseInput";
        RegisterClassW(&type);
        const HWND window = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&raw));
        const RAWINPUTDEVICE mouse{1, 2, 0, window}; // no INPUTSINK: the person's own mouse is not listened to
        CHECK(RegisterRawInputDevices(&mouse, 1, sizeof mouse));
        sink = window;
        for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;)
            DispatchMessageW(&m);
    }).detach();
    CHECK(until([&] { return sink.load() != nullptr; }));
    go_on(500);
    PostMessageW(sink, WM_INPUT, RIM_INPUT, 0);
    go_on(200);
    CHECK(raw == 0);
    x3cef_focus("tester", 1, 0);
    go_on(500);
    PostMessageW(sink, WM_INPUT, RIM_INPUT, 0);
    go_on(200);
    CHECK(raw == 1);

    // Focus: the last goes first, and the one before has it again; keep input
    CHECK(x3cef_focus("other", 1, 1) && x3cef_focused("tester") == 0 && x3cef_focused("other") == 3);
    CHECK(x3cef_focus("other", 0, 0) && x3cef_focused("tester") == 1);
    CHECK(pointer(WM_LBUTTONDOWN) == 0 && tap('Q') == 2);
    CHECK(x3cef_keep_input("tester", 1) && tap('E') == 0);
    CHECK(state_has("\"KeyE\""));
    x3cef_keep_input("tester", 0);
    for (int i = 0; i < 20; ++i) // typed just as focus comes back from another page
        CHECK(x3cef_focus("other", 1, 0) && x3cef_focus("other", 0, 0) && tap(VK_F14) == 2 && (go_on(i * 2), true));
    CHECK(until([] { return count_keys("\"F14\"") == 20; }, 3));
    go_on(600);
    const ULONGLONG typed = GetTickCount64();
    CHECK(x3cef_focus("other", 1, 0) && x3cef_focus("other", 0, 0) && tap(VK_F14) == 2 && until([] { return count_keys("\"F14\"") == 21; }, 3));
    std::printf("a key typed as focus moves is there after %llu ms\n", GetTickCount64() - typed);
    CHECK(GetTickCount64() - typed < 300); // the page's word that focus has moved, not the half second without it
    for (int i = 0; i < 40; ++i) { // a mod that asks for focus on every tick loses nothing typed
        CHECK(x3cef_focus("tester", 1, 0) && x3cef_keep_input("tester", i % 2) && tap(VK_F13) == (i % 2 ? 0 : 2));
        go_on(5);
    }
    CHECK(until([] { return count_keys("\"F13\"") == 40; }, 3));
    x3cef_keep_input("tester", 0);
    CHECK(key('R', false) == 1 && x3cef_focus("tester", 0, 0));
    CHECK(key('R', false) == 1 && key('R', true) == 1 && tap('R') == 0); // held over: the game never sees half a press
    CHECK(x3cef_focused(NULL) == 0 && !x3cef_cursor(nullptr, nullptr));

    // A browser that dies comes back with every page
    const int before = g_loaded;
    x3cef_focus("tester", 1, 1);
    const HANDLE browser = OpenProcess(PROCESS_TERMINATE, FALSE, browsers().front());
    CHECK(browser && TerminateProcess(browser, 9));
    CHECK(until([&] { return g_loaded > before; }, 25));
    CHECK(x3cef_focused(NULL) == 0); // and the game its keyboard
    until_page(1280, 720);

    // Removed: the page goes, the frame is the game's again
    CHECK(x3cef_remove("tester") && !x3cef_send("tester", "{}"));
    CHECK(until([&] { return near_to(frame(true).at(20, 20), {0.5f, 0, 0}); }, 5));
}

static bool port_open()
{
    const SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(13172);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool open = connect(s, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0;
    closesocket(s);
    return open;
}

static void example(const char* picture)
{
    CHECK(LoadLibraryW(L"example\\x3cef-hello.dll"));
    CHECK(until([] { return x3cef_focus("hello", 1, 1) == 1; })); // its F3 is read from the real keyboard, so the test opens it
    x3cef_send("hello", "{\"action\":\"open\"}");
    Picture p;
    CHECK(until([&] { p = frame(true); return p.at(640, 250)[0] < 0.2f; }, 25)); // the card's black
    go_on(300);
    for (int vk : {int{'V'}, int{'I'}, int{'C'}, VK_RETURN})
        tap(vk);
    go_on(500);
    point_at(600, 420);
    go_on(100);
    save(frame(true), picture);
    tap(VK_ESCAPE);
    CHECK(until([] { return x3cef_focused(NULL) == 0; }, 5));
    if (x3cef_remove("sky"))
        return; // for the pictures: no red behind it
    CHECK(until([&] { return near_to(frame(true).at(640, 250), {0.5f, 0, 0}); }, 5));
}

// The README's pictures, for scripts/make-images.py: pages of four mods at once, then the example's card
static void pictures()
{
    CHECK(x3cef_page("sky", "pictures-ui/sky.html", 0) && x3cef_zindex("sky", -1));
    CHECK(x3cef_page("hud", "pictures-ui/hud.html", 0) && x3cef_page("notice", "pictures-ui/notice.html", 0));
    CHECK(x3cef_page("shop", "pictures-ui/shop.html", 0));
    CHECK(until([] { return x3cef_focus("shop", 1, 1) == 1; }));
    go_on(4000);
    point_at(560, 405);
    go_on(500);
    save(frame(true), "picture-pages.ppm");
    for (const char* mod : {"shop", "hud", "notice"})
        CHECK(x3cef_remove(mod));
    example("picture-example.ppm");
}

static void tools()
{
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    CHECK(x3cef_page("tester", "tester-ui/index.html", 0));
    CHECK(until([] { return g_loaded == 1; }, 25));
    CHECK(port_open());
    go_on(1200); // it has seen the files once
    std::ofstream("tester-ui/edited.txt") << GetTickCount64();
    CHECK(until([] { return g_loaded == 2; }));
    DeleteFileW(L"tester-ui/edited.txt");
    CHECK(until([] { return g_loaded == 3; }));
    if (LoadLibraryW((L"mods\\x3Console.dll"))) {
        CHECK(until([] { return x3console_run("x3cef_pages") == 1; }));
        CHECK(x3cef_focus("tester", 1, 1) && x3console_run("x3cef_unfocus") == 1 && x3cef_focused(NULL) == 0);
        CHECK(x3console_run("x3cef_reload tester") == 1 && until([] { return g_loaded == 4; }));
        std::puts("x3Console's commands work");
    }
}

int main(int count, char** arguments)
{
    CHECK(count >= 2);
    const std::string mode = arguments[1];
    hdr = mode == "hdr10";
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetEnvironmentVariableW(L"X3CEF_TEST", L"1"); // no hooks on the desktop: input comes from here
    wchar_t folder[MAX_PATH];
    GetModuleFileNameW(nullptr, folder, MAX_PATH);
    *wcsrchr(folder, L'\\') = 0;
    SetCurrentDirectoryW(folder);
    WritePrivateProfileStringW(L"x3cef", L"devtools", mode == "tools" ? L"1" : L"0", (std::wstring(folder) + L"\\mods\\x3cef.ini").c_str());
    if (mode == "sdr") { // a player's first start: settings kept from an earlier run would hide what is missing
        std::error_code error;
        const ULONGLONG start = GetTickCount64(); // the browser of a run just before may still be ending
        while (std::filesystem::remove_all(std::filesystem::path(folder) / "mods/x3CEF/cache", error), error && GetTickCount64() - start < 10000)
            Sleep(50);
        std::printf("empty profile after %llu ms\n", GetTickCount64() - start);
        CHECK(!error);
    }
    CHECK(LoadLibraryW((std::wstring(folder) + L"\\mods\\x3CEF.dll").c_str()));
    g_input = reinterpret_cast<Input>(GetProcAddress(GetModuleHandleW(L"x3CEF.dll"), "x3cef_test_input"));
    Sleep(300); // its thread hooks the making of swap chains
    mode == "pictures" ? start_game(1920, 1080) : start_game(1280, 720);
    name_callbacks();
    if (mode == "api")
        api();
    else if (mode == "tools")
        tools();
    else if (mode == "example")
        example("frame-example.ppm");
    else if (mode == "screens")
        screens(until, listen_here(), [](const char* what) {
            std::lock_guard held(g_asked_lock);
            return std::any_of(g_asked.begin(), g_asked.end(), [&](const std::string& line) { return line.find(what) != line.npos; });
        });
    else if (mode == "pictures")
        pictures();
    else
        drawing(hdr ? "frame-hdr10.ppm" : "frame-sdr.ppm", count > 2 ? std::atoi(arguments[2]) : 0);
    if (mode != "tools")
        CHECK((WSAStartup(MAKEWORD(2, 2), new WSADATA) == 0) && !port_open());
    end_game();
}
