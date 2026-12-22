// x3cef-hello.dll: the smallest whole mod with a page. F3 opens and closes it.
// A mod that calls the game's natives would do what loop() does on its own tick instead of a thread.
#include "../x3cef.h"

#include <stdio.h>

static bool g_open = false;

static void open(bool on)
{
    g_open = on;
    x3cef_send("hello", on ? "{\"action\":\"open\"}" : "{\"action\":\"close\"}");
    x3cef_focus("hello", on, on);
}

// The page: fetch('https://hello/greet', {method: 'POST', body: JSON.stringify({name})})
static void on_greet(x3cef_call call, const char* json, void*)
{
    char answer[128];
    sprintf_s(answer, "{\"bytes\":%zu,\"seconds\":%llu}", strlen(json), GetTickCount64() / 1000);
    x3cef_reply(call, answer);
}

static void on_close(x3cef_call call, const char*, void*)
{
    open(false);
    x3cef_reply(call, NULL);
}

static DWORD WINAPI loop(void*)
{
    while (!x3cef_page("hello", "x3cef-hello-ui/index.html", 0)) // until x3CEF.dll is there
        Sleep(500);
    x3cef_on("hello", "greet", &on_greet, NULL);
    x3cef_on("hello", "close", &on_close, NULL);
    for (bool was = false;; Sleep(10)) {
        x3cef_poll("hello");
        DWORD front = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &front);
        const bool down = front == GetCurrentProcessId() && GetAsyncKeyState(VK_F3) < 0;
        if (down && !was && !g_open)
            open(true); // while it is open the page has the keys, F3 too: it asks to be closed itself
        was = down;
    }
}

BOOL APIENTRY DllMain(HMODULE, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH)
        if (const HANDLE thread = CreateThread(NULL, 0, &loop, NULL, 0, NULL))
            CloseHandle(thread);
    return TRUE;
}
