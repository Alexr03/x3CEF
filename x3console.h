/* x3Console's interface for other mods. Copy this one file into your mod: there is nothing to link,
 * and every call does nothing (and returns 0) when x3Console.dll is not installed.
 *
 *   static void heal(const char* args, void* user) { ... }
 *   x3console_register("heal", "[amount]", "restores health", &heal, NULL);
 *   x3console_print("mymod", "\x1b[32mready\x1b[0m");
 *
 * - Text is UTF-8 and may carry ANSI colour codes (ESC[31m and so on, 256-colour and RGB too).
 * - A command's function is called on x3Console's own thread, NOT the game's tick: if it calls
 *   natives or touches game state, queue the work for your own tick.
 * - Mods load in name order. If yours loads before x3Console.dll, register on your first tick, not in DllMain.
 */
#pragma once

#include <windows.h>

typedef void(__cdecl* x3console_command_fn)(const char* args, void* user);

static inline FARPROC x3console_export_(const char* name)
{
    HMODULE console = GetModuleHandleW(L"x3Console.dll");
    return console ? GetProcAddress(console, name) : NULL;
}

/* Adds text to the console under [source]. Several lines at once are fine. Any thread. */
static inline void x3console_print(const char* source, const char* text)
{
    FARPROC f = x3console_export_("x3console_print");
    if (f)
        ((void(__cdecl*)(const char*, const char*))f)(source, text);
}

/* Adds a command (one word, no spaces), or replaces the one of that name. 1 if added.
 * `args` names what follows the command, one word each, "<x> <y> [speed]": the console shows them
 * dimmed while the player types, and drops one for each word typed. "" for none.
 * `help` is one line saying what the command does. */
static inline int x3console_register(const char* name, const char* args, const char* help, x3console_command_fn fn, void* user)
{
    FARPROC f = x3console_export_("x3console_register");
    return f ? ((int(__cdecl*)(const char*, const char*, const char*, x3console_command_fn, void*))f)(name, args, help, fn, user) : 0;
}

/* Adds a row to your mod's menu in the console (Mods, then your mod), or replaces the one of that label. 1 if added.
 * `mod` is your mod's name as the console lists it: its log file's name without ".log", or any one word
 * if it has no log. The function is called with "" for args, on x3Console's own thread, like a command's:
 * to open your menu, set a flag your own tick reads. */
static inline int x3console_add_button(const char* mod, const char* label, x3console_command_fn fn, void* user)
{
    FARPROC f = x3console_export_("x3console_add_button");
    return f ? ((int(__cdecl*)(const char*, const char*, x3console_command_fn, void*))f)(mod, label, fn, user) : 0;
}

/* Runs a line as if typed, on the calling thread. 1 if the command exists and returned without a fault. */
static inline int x3console_run(const char* line)
{
    FARPROC f = x3console_export_("x3console_run");
    return f ? ((int(__cdecl*)(const char*))f)(line) : 0;
}
