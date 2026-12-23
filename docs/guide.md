# Making a page with x3CEF

x3CEF shows web pages in the game for other mods, in the way of FiveM's NUI: a page made for FiveM needs little or no
change. `examples\hello\` is a whole mod with a page; this guide says what each part does.

## The mod's side

Copy `include\x3cef.h` into your mod. There is nothing to link, and without `x3CEF.dll` every call does nothing and returns 0.

```cpp
#include "x3cef.h"

static void on_save(x3cef_call call, const char* json, void* user)
{
    // json is what the page sent. You are on your own tick here, so natives are fine.
    x3cef_reply(call, "{\"ok\":true}");
}

// once, on your first tick (not in DllMain: x3CEF.dll may load after your mod)
x3cef_page("mymod", "mymod-ui/index.html", 0);
x3cef_on("mymod", "save", &on_save, NULL);

// on every tick
x3cef_poll("mymod");

// to open it
x3cef_send("mymod", "{\"action\":\"open\"}");
x3cef_focus("mymod", 1, 1);
```

The path is beside your DLL, and must be in a folder of its own: the page may read everything in that folder.

| FiveM | x3CEF |
| --- | --- |
| `ui_page 'html/index.html'` | `x3cef_page("mymod", "mymod-ui/index.html", 0)` |
| `SendNUIMessage(data)` | `x3cef_send("mymod", json)` |
| `RegisterNUICallback('save', fn)` | `x3cef_on("mymod", "save", fn, user)` and `x3cef_poll` on the tick |
| `cb(data)` | `x3cef_reply(call, json)`, then or later, from any thread, once |
| `SetNuiFocus(keyboard, cursor)` | `x3cef_focus("mymod", keyboard, cursor)` |
| `SetNuiFocusKeepInput(on)` | `x3cef_keep_input("mymod", on)` |
| `IsNuiFocused()` | `x3cef_focused("mymod")`, or `NULL` for any page |
| `GetNuiCursorPosition()` | `x3cef_cursor(&x, &y)` |
| `SetNuiZindex(z)` | `x3cef_zindex("mymod", z)` |
| resource stopped | `x3cef_remove("mymod")` |

## The page's side

```js
addEventListener('message', e => { if (e.data.action === 'open') show(); });

const answer = await fetch(`https://${GetParentResourceName()}/save`, {
  method: 'POST', body: JSON.stringify({volume: 5}),
}).then(r => r.json());
```

| Address | What it is |
| --- | --- |
| `https://x3cef-mymod/file`, `x3cef://mymod/file` | The mod's files. Any mod's page may use them. Without the network, a script reads a mod that registered later by `x3cef://` only. The page itself is loaded from the `https` one, so relative paths work |
| `nui://mymod/file`, `https://cfx-nui-mymod/file` | The same files, by FiveM's names |
| `https://mymod/save` | The mod's callback `save`. Only for its own page |

- A path that is no file and has no dot in its last part (`/settings`) gives the page itself, for React's and Vue's routers.
- The page covers the whole game and is see-through until it draws. Hide what is not in use: the page stays loaded.
  `color-scheme: dark` on the page makes its background solid; set dark colours yourself instead.
- One page has focus at a time. The one focused last is in front, and when it lets go the one before has focus again.
- A page with the keyboard gets every key but Alt combinations and the Windows keys, so it must offer a way out:
  handle Esc and call your mod to close it.
- `localStorage` is kept between runs. Sounds may play at once. Not available: other windows, `alert`, file dialogs,
  downloads, camera and microphone, input methods for Chinese, Japanese and Korean, a cursor of your own picture.

## Screens in the world

A page can also go on a prop that has a screen, such as a television. It has been seen
working in the game, on televisions a mod spawned and on the game's own. It needs the game's build 1.0.2.1; on another, `x3cef_screen` returns 0 and the rest works.

```c
// all of this on your tick, on the game's script thread
x3cef_screen("mymod-tv", "mymod-ui/tv.html", 1024, 576, 0); // a page of its own, with a name of its own
x3cef_screen_put("mymod-tv", &tv, NULL);                    // tv: the game's 16-byte reference to the prop
x3cef_poll("mymod-tv");                                     // every tick: keeps the picture moving
x3cef_send("mymod-tv", "{\"channel\":3}");                  // messages and callbacks as for any page
x3cef_remove("mymod-tv");
```

`x3cef_screens_near(at, 25, tvs, 32)` lists the props near a point that take a picture, the game's own televisions too.

A television gives off no light, so after dark its page is too dark to read. The game stands a lit panel in front of its
own: `x3cef_screen_put` then uses that by itself and returns 2, and `x3cef_screen_take` gives the television its channel
back. The game still varies that panel's light with the show, so the page brightens and dims. When it returns 1 the page is on the television itself, and you can add a panel: spawn `le_screen_tv_16x9_02a` on the
glass, which `x3cef_screen_fit(&tv, fit)` measures, put the screen on the panel and take it off the television. The fit is 0
until the television has been in view, so ask again each tick. `stand_panel` in `research/screentest` does the sums.

A page is as loud from across the room as from close by: `x3cef_screen_mute("mymod-tv", 1)` when the player walks away.

One screen can be on many props, and with `X3CEF_NETWORK` it can be a web site. `docs/dui.md` has which models work.

`x3cef_focus("mymod-tv", 1, 1)` gives it the keyboard and the mouse, with a cursor on the screen itself, until the player
presses Esc or you take them back; `x3cef_focused` tells you. Move the camera there yourself: `research/screentest` shows how.

## The internet

A page can reach nothing but mods' files unless its mod asks with `X3CEF_NETWORK`. With that it may also be an address,
which is how to use a development server:

```cpp
x3cef_page("mymod", "http://localhost:5173/", X3CEF_NETWORK);
```

## While you work on it

Put this in `x3cef.ini` beside `x3CEF.dll`, and start the game again:

```ini
[x3cef]
devtools = 1
```

- Open `http://localhost:13172` in Chrome or Edge for the developer tools, as in FiveM. Leave it off when you only play:
  any program on the PC can use that port.
- A page loads again when a file in its folder changes.
- `mods\x3CEF\browser.log` holds every page's `console.log`, files that were not found and requests that were refused.
- With x3Console: `x3cef_pages`, `x3cef_reload [mod]`, `x3cef_unfocus` (when a page will not let go), `nui_devtools`.

For TypeScript, copy `include\x3cef.d.ts` into your project.
