// Keyboard and mouse for the page in front, and away from the game.
//
// The runner and its mods read input in three ways: they poll GetAsyncKeyState, they get window messages, and
// they read the raw mouse on a window of their own (VODKA's, TrueKeys' or the game's). Low-level hooks that
// swallow an event stop the first two. For the third a message hook sits on whichever thread owns the window
// the raw mouse goes to and takes those messages out; the registration itself is left alone, because VODKA's
// raw-mouse thread ends for good when it finds the mouse registered to someone else.
#include "x3cef.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

// CEF's numbers, so the game's side needs none of its headers.
enum { kShift = 1 << 1, kControl = 1 << 2, kAlt = 1 << 3, kLeft = 1 << 4, kMiddle = 1 << 5, kRight = 1 << 6, kCaps = 1 << 0, kNum = 1 << 8, kKeypad = 1 << 9, kRepeat = 1 << 13 };
enum { kRawDown = 0, kUp = 2, kChar = 3 };

namespace {

std::mutex g_lock; // for what follows
bool g_keyboard = false, g_cursor = false, g_keep = false;
float g_x = 0, g_y = 0;
bool g_placed = false;                      // the cursor has been somewhere; it starts in the middle
bool g_down[256]{};                         // as the page knows them, mouse buttons too
bool g_taken[256]{};                        // pressed while the page had it: the game never saw the press, so it gets no release
ULONGLONG g_raw_at = 0;                     // when the raw mouse last moved the cursor
int g_clicks = 0, g_click_button = -1;      // for double clicks
float g_click_x = 0, g_click_y = 0;
DWORD g_click_at = 0;
bool g_test = false; // the test's own window is never in front

int g_screen = 0, g_width = 0, g_height = 0; // the screen in the world that has them, if one does

DWORD g_thread = 0; // the hooks'
constexpr UINT kFocusChanged = WM_APP, kLeave = WM_APP + 1;

bool game_in_front()
{
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return g_test || process == GetCurrentProcessId();
}

float width() { return static_cast<float>(g_screen ? g_width : static_cast<int>(g_shared->width)); }
float height() { return static_cast<float>(g_screen ? g_height : static_cast<int>(g_shared->height)); }

// Page pixels for one of the game window's. A screen in the world is taken to fill the window's height.
float scale()
{
    RECT client{};
    if (g_screen)
        return !g_test && GetClientRect(GetForegroundWindow(), &client) && client.bottom ? height() / static_cast<float>(client.bottom) : 1.f;
    return !g_test && GetClientRect(GetForegroundWindow(), &client) && client.right ? static_cast<float>(g_shared->width) / static_cast<float>(client.right) : 1.f;
}

int modifiers()
{
    int out = 0;
    if (g_down[VK_LSHIFT] || g_down[VK_RSHIFT])
        out |= kShift;
    if (g_down[VK_LCONTROL] || g_down[VK_RCONTROL])
        out |= kControl;
    if (g_down[VK_LMENU] || g_down[VK_RMENU])
        out |= kAlt;
    if (g_down[VK_LBUTTON])
        out |= kLeft;
    if (g_down[VK_MBUTTON])
        out |= kMiddle;
    if (g_down[VK_RBUTTON])
        out |= kRight;
    if (GetKeyState(VK_CAPITAL) & 1)
        out |= kCaps;
    if (GetKeyState(VK_NUMLOCK) & 1)
        out |= kNum;
    return out;
}

void step(float dx, float dy)
{
    g_x = std::clamp(g_x + dx, 0.f, std::max(0.f, width() - 1));
    g_y = std::clamp(g_y + dy, 0.f, std::max(0.f, height() - 1));
    to_browser(wire(Kind::move, static_cast<int>(g_x), static_cast<int>(g_y), modifiers()));
}

// Another program has this combination as its hotkey; it would not get it if we took it. As in x3Console.
bool someone_elses_hotkey(UINT vk)
{
    UINT mods = 0;
    if (g_down[VK_LCONTROL] || g_down[VK_RCONTROL])
        mods |= MOD_CONTROL;
    if (g_down[VK_LSHIFT] || g_down[VK_RSHIFT])
        mods |= MOD_SHIFT;
    if (!(mods & MOD_CONTROL) && !(vk >= VK_F1 && vk <= VK_F24))
        return false; // plain and Shift keys type
    constexpr int kProbe = 0x3CEF;
    if (RegisterHotKey(nullptr, kProbe, mods, vk)) {
        UnregisterHotKey(nullptr, kProbe);
        return false;
    }
    return GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED;
}

// One key event of the game's. True if it is kept from the game.
bool on_key(WPARAM message, const KBDLLHOOKSTRUCT& key)
{
    const UINT vk = key.vkCode;
    if (vk >= 256)
        return false;
    std::lock_guard held(g_lock);
    const bool up = key.flags & LLKHF_UP;
    if (up && !g_keyboard) { // a press the page took is released in silence
        const bool ours = g_taken[vk];
        g_taken[vk] = g_down[vk] = false;
        return ours;
    }
    if (!g_keyboard)
        return g_taken[vk]; // held since the page had the keyboard: still not the game's
    const bool modifier = (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_CAPITAL || vk == VK_NUMLOCK;
    const bool alt_gr = g_down[VK_RMENU] && g_down[VK_LCONTROL]; // types
    const bool alt = (g_down[VK_LMENU] || g_down[VK_RMENU]) && !alt_gr;
    // Windows' own: Alt+Tab, Alt+F4 and the like, the Windows keys and Print Screen.
    if (!modifier && !up && (alt || vk == VK_LWIN || vk == VK_RWIN || vk == VK_SNAPSHOT || GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0 || someone_elses_hotkey(vk)))
        return false;
    const bool repeat = !up && g_down[vk];
    const bool known = g_down[vk]; // a release the page saw no press of is the game's alone
    g_down[vk] = !up;
    if (up && !known)
        return false;
    if (g_screen && vk == VK_ESCAPE) { // a web site knows no other way out
        if (!up)
            PostThreadMessageW(g_thread, kLeave, 0, 0);
        g_taken[vk] = !up;
        return true;
    }

    // The scan code itself, not a window message's lParam: with that, a page's event.code stays empty.
    const int native = static_cast<int>(key.scanCode & 0xFF) | (key.flags & LLKHF_EXTENDED ? 0xE000 : 0);
    int mods = modifiers() | (repeat ? kRepeat : 0);
    if (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE)
        mods |= kKeypad;
    UINT plain = vk; // Chromium wants the key without its side; the scan code tells which it was
    if (vk == VK_LSHIFT || vk == VK_RSHIFT)
        plain = VK_SHIFT;
    else if (vk == VK_LCONTROL || vk == VK_RCONTROL)
        plain = VK_CONTROL;
    else if (vk == VK_LMENU || vk == VK_RMENU)
        plain = VK_MENU;
    to_browser(wire(Kind::key, up ? kUp : kRawDown, plain, native, mods, 0));
    if (!up && !modifier) {
        BYTE state[256]{};
        for (int i = 0; i < 256; ++i)
            state[i] = g_down[i] ? 0x80 : 0;
        state[VK_SHIFT] = state[VK_LSHIFT] | state[VK_RSHIFT];
        state[VK_CONTROL] = state[VK_LCONTROL] | state[VK_RCONTROL];
        state[VK_MENU] = state[VK_LMENU] | state[VK_RMENU];
        state[VK_CAPITAL] = GetKeyState(VK_CAPITAL) & 1;
        wchar_t typed[8];
        // shortcut: dead keys compose, input methods (Chinese, Japanese, Korean) do not; those need CEF's IME calls.
        const int count = ToUnicodeEx(vk, key.scanCode, state, typed, 8, 0, GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr)));
        if (alt_gr)
            mods &= ~(kControl | kAlt);
        for (int i = 0; i < count; ++i)
            to_browser(wire(Kind::key, kChar, static_cast<int>(typed[i]), native, mods, static_cast<int>(typed[i])));
    }
    (void)message;
    if (g_keep || modifier) { // the modifiers go on: Alt+Tab needs them, and other programs' hotkeys
        return false;
    }
    if (up) {
        const bool ours = g_taken[vk];
        g_taken[vk] = false;
        return ours;
    }
    return g_taken[vk] = true;
}

bool on_mouse(WPARAM message, const MSLLHOOKSTRUCT& event)
{
    std::lock_guard held(g_lock);
    int vk = 0;
    bool up = false;
    switch (message) {
    case WM_LBUTTONUP: up = true; [[fallthrough]];
    case WM_LBUTTONDOWN: vk = VK_LBUTTON; break;
    case WM_RBUTTONUP: up = true; [[fallthrough]];
    case WM_RBUTTONDOWN: vk = VK_RBUTTON; break;
    case WM_MBUTTONUP: up = true; [[fallthrough]];
    case WM_MBUTTONDOWN: vk = VK_MBUTTON; break;
    case WM_XBUTTONUP: up = true; [[fallthrough]];
    case WM_XBUTTONDOWN: vk = HIWORD(event.mouseData) == XBUTTON2 ? VK_XBUTTON2 : VK_XBUTTON1; break;
    default: break;
    }
    if (!g_cursor) {
        if (!vk)
            return false;
        const bool ours = g_taken[vk];
        if (up)
            g_taken[vk] = g_down[vk] = false;
        return ours && up;
    }
    if (message == WM_MOUSEMOVE) {
        // A move names the point the cursor would go to. It stays where it is, and ours takes the step, unless
        // the raw mouse does: the runner holds the system's cursor to one point in the world.
        POINT now{};
        if (GetTickCount64() - g_raw_at > 500 && (g_test || GetCursorPos(&now)))
            step(static_cast<float>(event.pt.x - now.x) * scale(), static_cast<float>(event.pt.y - now.y) * scale());
    } else if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
        const int by = static_cast<short>(HIWORD(event.mouseData));
        to_browser(wire(Kind::wheel, static_cast<int>(g_x), static_cast<int>(g_y), modifiers(), message == WM_MOUSEHWHEEL ? by : 0, message == WM_MOUSEWHEEL ? by : 0));
    } else if (vk) {
        if (up && !g_down[vk])
            return false; // pressed in the game, before the page had the mouse
        g_down[vk] = !up;
        const int button = vk == VK_LBUTTON ? 0 : vk == VK_MBUTTON ? 1 : vk == VK_RBUTTON ? 2 : -1; // CEF knows no side buttons
        if (!up) {
            const bool again = button == g_click_button && event.time - g_click_at <= GetDoubleClickTime() && std::fabs(g_x - g_click_x) < 4 && std::fabs(g_y - g_click_y) < 4;
            g_clicks = again ? g_clicks % 3 + 1 : 1;
            g_click_button = button;
            g_click_at = event.time;
            g_click_x = g_x;
            g_click_y = g_y;
        }
        if (button >= 0)
            to_browser(wire(Kind::click, static_cast<int>(g_x), static_cast<int>(g_y), modifiers(), button, up, g_clicks));
        if (!g_keep) {
            const bool ours = !up || g_taken[vk];
            g_taken[vk] = !up;
            return ours;
        }
    }
    return !g_keep;
}

LRESULT CALLBACK keys(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION && game_in_front() && on_key(w, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(l)))
        return 1;
    return CallNextHookEx(nullptr, code, w, l);
}

LRESULT CALLBACK mouse(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION && game_in_front() && on_mouse(w, *reinterpret_cast<const MSLLHOOKSTRUCT*>(l)))
        return 1;
    return CallNextHookEx(nullptr, code, w, l);
}

// On the thread that owns the raw mouse's window: its messages move the page's cursor and go no further.
LRESULT CALLBACK raw(int code, WPARAM removed, LPARAM l)
{
    MSG& message = *reinterpret_cast<MSG*>(l);
    if (code == HC_ACTION && removed == PM_REMOVE && message.message == WM_INPUT) {
        std::lock_guard held(g_lock);
        RAWINPUT in{};
        UINT size = sizeof in;
        const bool read = GetRawInputData(reinterpret_cast<HRAWINPUT>(message.lParam), RID_INPUT, &in, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1);
        if (g_cursor && (g_test || (read && in.header.dwType == RIM_TYPEMOUSE)) && game_in_front()) {
            if (read && !(in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (in.data.mouse.lLastX || in.data.mouse.lLastY)) {
                g_raw_at = GetTickCount64();
                step(static_cast<float>(in.data.mouse.lLastX) * scale(), static_cast<float>(in.data.mouse.lLastY) * scale());
            }
            if (!g_keep) {
                DefWindowProcW(message.hwnd, WM_INPUT, message.wParam, message.lParam); // Windows frees the input there
                message.message = WM_NULL;
            }
        }
    }
    return CallNextHookEx(nullptr, code, removed, l);
}

// The thread whose window the process's raw mouse goes to, 0 if there is none. Says when that changes: Windows sends it
// to one window only, and whoever takes it stops another mod's camera.
DWORD raw_mouse_thread()
{
    static HWND owner = nullptr;
    static DWORD flags = ~0u;
    auto now = [](HWND window, DWORD how) {
        if (window == owner && how == flags)
            return;
        owner = window, flags = how;
        wchar_t type[64] = L"";
        GetClassNameW(window, type, 64);
        say("the raw mouse goes to %ls (window %p, flags 0x%lX)", !window ? L"no window" : *type ? type : L"a window that is gone", static_cast<void*>(window), how);
    };
    RAWINPUTDEVICE list[32];
    UINT count = 32;
    const UINT got = GetRegisteredRawInputDevices(list, &count, sizeof(RAWINPUTDEVICE));
    for (UINT i = 0; got != static_cast<UINT>(-1) && i < got; ++i)
        if (list[i].usUsagePage == 1 && list[i].usUsage == 2) {
            now(list[i].hwndTarget, list[i].dwFlags);
            return GetWindowThreadProcessId(list[i].hwndTarget ? list[i].hwndTarget : GetForegroundWindow(), nullptr);
        }
    if (got != static_cast<UINT>(-1))
        now(nullptr, 0);
    return 0;
}

DWORD WINAPI input_thread(void*)
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&input_thread), &self);
    // Hooked from the start, not when a page first has focus: the last hook goes first, and x3Console, which
    // loads after us, must have its key before a page does.
    if (!g_test && (!SetWindowsHookExW(WH_KEYBOARD_LL, &keys, self, 0) || !SetWindowsHookExW(WH_MOUSE_LL, &mouse, self, 0)))
        say("the keyboard and mouse could not be hooked: Windows error %lu", GetLastError());
    HHOOK on_raw = nullptr;
    DWORD hooked = 0;
    SetTimer(nullptr, 0, 200, nullptr);
    for (MSG message; GetMessageW(&message, nullptr, 0, 0) > 0;) {
        if (message.message == kLeave)
            leave_screen();
        if (message.message != kFocusChanged && message.message != WM_TIMER)
            continue;
        const bool wanted = [] { std::lock_guard held(g_lock); return g_cursor; }();
        const DWORD owner = raw_mouse_thread(); // looked at again and again: its owner can change
        const DWORD thread = wanted ? owner : 0;
        if (thread == hooked)
            continue;
        if (on_raw)
            UnhookWindowsHookEx(on_raw);
        on_raw = thread ? SetWindowsHookExW(WH_GETMESSAGE, &raw, self, thread) : nullptr;
        hooked = on_raw ? thread : 0;
    }
    return 0;
}

} // namespace

void input_start()
{
    wchar_t test[4]{};
    g_test = GetEnvironmentVariableW(L"X3CEF_TEST", test, 4) && test[0] == L'1';
    if (const HANDLE thread = CreateThread(nullptr, 0, &input_thread, nullptr, 0, &g_thread))
        CloseHandle(thread);
}

void input_focus(bool keyboard, bool cursor, bool keep, int screen, int width_, int height_)
{
    {
        std::lock_guard held(g_lock);
        if (keyboard && !g_keyboard)
            for (int vk : {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU})
                g_down[vk] = !g_test && GetAsyncKeyState(vk) < 0;
        if (screen != g_screen)
            g_placed = false;
        g_screen = screen;
        g_width = width_;
        g_height = height_;
        if (cursor && !g_placed) {
            g_x = width() / 2;
            g_y = height() / 2;
            g_placed = true;
        }
        if (cursor)
            to_browser(wire(Kind::move, static_cast<int>(g_x), static_cast<int>(g_y), 0));
        else if (g_cursor)
            to_browser(wire(Kind::leave));
        g_keyboard = keyboard;
        g_cursor = cursor;
        g_keep = keep;
    }
    PostThreadMessageW(g_thread, kFocusChanged, 0, 0);
}

bool input_cursor(float& x, float& y)
{
    std::lock_guard held(g_lock);
    x = g_x;
    y = g_y;
    return g_cursor && !g_screen;
}

bool input_screen_cursor(int screen, int& x, int& y)
{
    std::lock_guard held(g_lock);
    if (!g_cursor || g_screen != screen)
        return false;
    x = static_cast<int>(g_x);
    y = static_cast<int>(g_y);
    return true;
}

// For the tests, which must not touch the desktop: one event as the hooks would have got it. Refused in the game.
extern "C" __declspec(dllexport) int __cdecl x3cef_test_input(UINT message, const void* event)
{
    if (!g_test)
        return -1;
    return message >= WM_KEYFIRST && message <= WM_KEYLAST ? on_key(message, *static_cast<const KBDLLHOOKSTRUCT*>(event)) : on_mouse(message, *static_cast<const MSLLHOOKSTRUCT*>(event));
}
