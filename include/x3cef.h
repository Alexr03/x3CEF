/* x3CEF's interface for other mods: web pages in the game, in the way of FiveM's NUI.
 * Copy this one file into your mod: there is nothing to link, and every call does nothing (and returns 0)
 * when x3CEF.dll is not installed.
 *
 *   static void save(x3cef_call call, const char* json, void* user) { ...; x3cef_reply(call, "{\"ok\":true}"); }
 *
 *   x3cef_page("mymod", "mymod-ui/index.html", 0);       once, on your first tick
 *   x3cef_on("mymod", "save", &save, NULL);              the page: fetch('https://mymod/save', {method: 'POST', body: ...})
 *   x3cef_send("mymod", "{\"action\":\"open\"}");        the page: window.addEventListener('message', e => e.data.action)
 *   x3cef_focus("mymod", 1, 1);                          keyboard and mouse go to the page
 *   x3cef_poll("mymod");                                 on every tick: your callbacks run here
 *
 * - A mod's name is lower case letters, digits, - and _ (48 at most): it is part of the page's address.
 * - Text is UTF-8. Every function may be called on any thread; callbacks run only inside x3cef_poll, on its thread.
 * - Mods load in name order: call these from your first tick, not from DllMain.
 */
#pragma once

#include <windows.h>

typedef unsigned long long x3cef_call;
typedef void(__cdecl* x3cef_callback_fn)(x3cef_call call, const char* json, void* user);

#define X3CEF_NETWORK 1 /* the page may use the internet and localhost; without it, nothing beyond mods' own files */

#define X3CEF_KEYBOARD 1 /* what x3cef_focused returns */
#define X3CEF_CURSOR 2

static inline FARPROC x3cef_export_(const char* name)
{
    HMODULE cef = GetModuleHandleW(L"x3CEF.dll");
    return cef ? GetProcAddress(cef, name) : NULL;
}

/* Shows a page over the whole game: `path` is its file, beside your mod's DLL ("mymod-ui/index.html"), and the page may
 * use everything in that file's folder. With X3CEF_NETWORK it may be an address instead ("http://localhost:5173/").
 * The page is see-through until it draws something. Called again, it replaces the mod's page. 1 if accepted. */
static inline int x3cef_page(const char* mod, const char* path, int flags)
{
    HMODULE self = NULL;
    FARPROC f = x3cef_export_("x3cef_page_");
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&x3cef_export_, &self);
    return f ? ((int(__cdecl*)(HMODULE, const char*, const char*, int))f)(self, mod, path, flags) : 0;
}

/* Takes the mod's page, focus and callbacks away. Call it before your DLL is unloaded. */
static inline int x3cef_remove(const char* mod)
{
    FARPROC f = x3cef_export_("x3cef_remove");
    return f ? ((int(__cdecl*)(const char*))f)(mod) : 0;
}

/* Sends JSON to the page, as a "message" event whose data is the value. Kept until the page has loaded. */
static inline int x3cef_send(const char* mod, const char* json)
{
    FARPROC f = x3cef_export_("x3cef_send");
    return f ? ((int(__cdecl*)(const char*, const char*))f)(mod, json) : 0;
}

/* Names a function the page can call with fetch('https://<mod>/<name>'). `json` is the request's body, "" for none.
 * Every call must be answered once with x3cef_reply, then or later: the page's fetch waits for it. */
static inline int x3cef_on(const char* mod, const char* name, x3cef_callback_fn fn, void* user)
{
    FARPROC f = x3cef_export_("x3cef_on");
    return f ? ((int(__cdecl*)(const char*, const char*, x3cef_callback_fn, void*))f)(mod, name, fn, user) : 0;
}

/* Answers a call, with JSON (NULL for {}). */
static inline int x3cef_reply(x3cef_call call, const char* json)
{
    FARPROC f = x3cef_export_("x3cef_reply");
    return f ? ((int(__cdecl*)(x3cef_call, const char*))f)(call, json) : 0;
}

/* Runs the callbacks the page has called since the last time, on this thread. Returns how many. */
static inline int x3cef_poll(const char* mod)
{
    FARPROC f = x3cef_export_("x3cef_poll");
    return f ? ((int(__cdecl*)(const char*))f)(mod) : 0;
}

/* Gives the page the keyboard, the mouse (with a cursor) or both, and takes them from the game; 0, 0 gives them back.
 * The page focused last is in front; when it lets go, the one focused before it has them again.
 * With a screen in the world (x3cef_screen) the cursor is drawn on it, and Esc is the player's way out: x3cef_focused
 * then returns 0. Bringing the camera there is the mod's part. */
static inline int x3cef_focus(const char* mod, int keyboard, int cursor)
{
    FARPROC f = x3cef_export_("x3cef_focus");
    return f ? ((int(__cdecl*)(const char*, int, int))f)(mod, keyboard, cursor) : 0;
}

/* While the page has focus, the game gets the keys and the mouse too. */
static inline int x3cef_keep_input(const char* mod, int on)
{
    FARPROC f = x3cef_export_("x3cef_keep_input");
    return f ? ((int(__cdecl*)(const char*, int))f)(mod, on) : 0;
}

/* What the page has now: X3CEF_KEYBOARD, X3CEF_CURSOR, both or 0. With NULL: what any page has. */
static inline int x3cef_focused(const char* mod)
{
    FARPROC f = x3cef_export_("x3cef_focused");
    return f ? ((int(__cdecl*)(const char*))f)(mod) : 0;
}

/* Where the page's cursor is, in the game's pixels. 1 if a page has the mouse. */
static inline int x3cef_cursor(int* x, int* y)
{
    FARPROC f = x3cef_export_("x3cef_cursor");
    return f ? ((int(__cdecl*)(int*, int*))f)(x, y) : 0;
}

/* Pages with a higher z are in front (0 at first); a focused page is in front of them all. */
static inline int x3cef_zindex(const char* mod, int z)
{
    FARPROC f = x3cef_export_("x3cef_zindex");
    return f ? ((int(__cdecl*)(const char*, int))f)(mod, z) : 0;
}

/* Pages on screens in the world, as FiveM's DUI. A screen is a page of its own, of `width` x `height` pixels (16 to
 * 2048), with a name of its own ("mymod-tv"): x3cef_send, x3cef_on and x3cef_remove work with that name. All of the
 * calls below, and x3cef_poll with the screen's name, must come from your tick on the game's script thread: x3cef_poll
 * is what keeps the screen moving. 0 when refused, and on a build of the game x3CEF does not know (x3cef.log says why). */
static inline int x3cef_screen(const char* name, const char* path, int width, int height, int flags)
{
    HMODULE self = NULL;
    FARPROC f = x3cef_export_("x3cef_screen_");
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&x3cef_export_, &self);
    return f ? ((int(__cdecl*)(HMODULE, const char*, const char*, int, int, int))f)(self, name, path, width, height, flags) : 0;
}

/* Shows the screen on a prop whose model has one (a television, a monitor). `entity` points at the game's 16-byte
 * reference to it. `area` is the part of the model's screen texture that can be seen, as x, y, width, height from 0 to 1;
 * NULL for what x3CEF knows of the model, or all of it. One screen can be on many props. 2 when it is on a lit panel: the
 * prop is one, or a television the game has put one in front of, which gets its own channel back when you take it off. */
static inline int x3cef_screen_put(const char* name, const void* entity, const float* area)
{
    FARPROC f = x3cef_export_("x3cef_screen_put");
    return f ? ((int(__cdecl*)(const char*, const void*, const float*))f)(name, entity, area) : 0;
}

/* A television without a panel (x3cef_screen_put gave 1) gives off no light, so its page is dark at night. Add one: spawn
 * le_screen_tv_16x9_02a (0.532 x 0.298 m, lying on its back, its picture to the sky), put the screen on that, and take it
 * off the television. This tells where the glass is, to fit the panel to it: the middle of its front as x, y and z in the
 * model's own space (its front is to -y), how far it leans forward in radians, its width and its height in metres. 0 until
 * the prop has been in view, so ask again on later ticks, and for a model without a screen. */
static inline int x3cef_screen_fit(const void* entity, float out[6])
{
    FARPROC f = x3cef_export_("x3cef_screen_fit");
    return f ? ((int(__cdecl*)(const void*, float*))f)(entity, out) : 0;
}

/* The props within `radius` metres of `at` (x, y, z) that take a picture, televisions above all, the nearest first: up
 * to `most` of them into `entities`, 16 bytes each. Those that are part of the map too, which the game's own search does
 * not tell. How many there are. Not for every tick: it looks through all props. */
static inline int x3cef_screens_near(const float at[3], float radius, void* entities, int most)
{
    FARPROC f = x3cef_export_("x3cef_screens_near");
    return f ? ((int(__cdecl*)(const float*, float, void*, int))f)(at, radius, entities, most) : 0;
}

/* Silences the screen's page, or lets it be heard again: a page is as loud from across a room as from close by, so do
 * this by how far the player is. */
static inline int x3cef_screen_mute(const char* name, int on)
{
    FARPROC f = x3cef_export_("x3cef_screen_mute");
    return f ? ((int(__cdecl*)(const char*, int))f)(name, on) : 0;
}

/* Takes it off the prop again, or off all of them with NULL. */
static inline int x3cef_screen_take(const char* name, const void* entity)
{
    FARPROC f = x3cef_export_("x3cef_screen_take");
    return f ? ((int(__cdecl*)(const char*, const void*))f)(name, entity) : 0;
}

/* Draws it for this frame where the game's sprites go now: the player's screen, or a render target you have chosen.
 * From 0 to 1, x and y the top left. 0 while it has no picture yet. */
static inline int x3cef_screen_draw(const char* name, float x, float y, float width, float height)
{
    FARPROC f = x3cef_export_("x3cef_screen_draw");
    return f ? ((int(__cdecl*)(const char*, float, float, float, float))f)(name, x, y, width, height) : 0;
}
