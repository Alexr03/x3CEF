<p align="center"><img src="docs/x3cef-title.png" alt="x3CEF" width="860"></p>

<p align="center">
  <img src="https://img.shields.io/badge/version-0.1.0-008cff" alt="Version 0.1.0">
  <img src="https://img.shields.io/badge/game%20build-any-008cff" alt="Any game build">
  <img src="https://img.shields.io/badge/license-MIT-008cff" alt="MIT licence">
</p>

x3CEF lets other mods show web pages in GTA VI, in the way of FiveM's NUI: menus, HUDs and shops in HTML, CSS and
JavaScript. Players install it because another mod needs it; alone it shows nothing and does not even start its browser.

<p align="center"><img src="docs/x3cef-pages.png" alt="A shop menu, a speedometer and a notice, each the page of another mod" width="860"></p>

## What it does

GTA VI has no way for a mod to show a page, so each mod has to bring a drawing library or a whole browser. With x3CEF they
share one.

- **A page for each mod.** Every mod gets one of its own over the whole game, see-through where it draws nothing.
- **Messages both ways.** The mod sends JSON to its page; the page calls the mod with `fetch` and gets an answer.
- **FiveM's names work.** `nui://`, `https://cfx-nui-<mod>`, `GetParentResourceName()` and `message` events are there, so a
  page made for FiveM needs little or no change. x3CEF's own are `x3cef://<mod>` and `https://x3cef-<mod>`.
- **Keyboard and mouse.** A page takes them from the game while it needs them, with a cursor, and gives them back.
- **Off the internet.** A page reaches nothing but mods' files unless its mod asks for the network.
- **Tools for authors.** Chromium's developer tools, and pages that load again when you save.

## Example

A form, and the mod that answers it. This is [`examples/hello`](examples/hello), shortened:

<p align="center"><img src="docs/x3cef-code.png" alt="The code of a page and of its mod, beside the page they show" width="860"></p>

The pages in both pictures are drawn by x3CEF. The street behind them is a drawing, not the game.

## Install

There is no release to download yet: [build it](#build-it-yourself), then

1. Drag `x3CEF.dll` and the folder `x3CEF` into your runner's mods folder (make the folder if it is not there).
2. Add the mods that use it, and start the game.

To remove x3CEF, delete `x3CEF.dll`, the folder `x3CEF`, and `x3cef.ini` and `x3cef.log` beside them.

It uses no addresses of the game, so it does not depend on the game's build.

## For mod authors

Copy [`x3cef.h`](include/x3cef.h) into your mod. There is nothing to link, and every call does nothing when x3CEF is not
installed.

```c
#include "x3cef.h"

x3cef_page("mymod", "mymod-ui/index.html", 0);      // once, on your first tick
x3cef_on("mymod", "save", &on_save, NULL);          // the page: fetch('https://mymod/save', ...)
x3cef_poll("mymod");                                // on every tick: your callbacks run here

x3cef_send("mymod", "{\"action\":\"open\"}");       // the page: a "message" event
x3cef_focus("mymod", 1, 1);                         // keyboard and mouse to the page
```

[The guide](docs/guide.md) has the rest: every FiveM call beside x3CEF's, the addresses, the network, developer tools.

## Settings file

`x3cef.ini`, beside the DLL, read when the game starts.

| Setting | Default | Meaning |
| --- | --- | --- |
| `devtools` | 0 | 1 opens the developer tools at `http://localhost:13172` and loads a page again when its files change. For authors: any program on the PC can use that port. |

## Good to know

- **Seen in the game with one mod.** The example ran at 3440x1440 with HDR10 and DLSS frame generation on (Vodka). Several
  mods at once and the rest are tested outside the game only.
- **It is large.** The browser takes about 340 MB on disk.
- **Google.** While any page has the network, Chromium may make a call of its own to google.com. Without, it connects to
  nothing.
- **Pages on screens in the world are new.** They work on [the game's televisions](docs/dui.md), its own and those a mod
  spawns, and are lit at night.
- **Not there.** Input methods for Chinese, Japanese and Korean, file dialogs, downloads, camera and microphone.

## Build it yourself

Needs CMake and Visual Studio's C++ tools. Unpack CEF 156.0.35 (windows64, minimal) and name its folder:

```powershell
cmake -S . -B build -A x64 -DCEF_ROOT=<folder>
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release
```

`build\mods` then holds what goes in the mods folder. The tests are a game of their own that is never shown.
[How it works](docs/how-it-works.md) says what is where. `scripts\make-images.py` draws the pictures above, no game needed.

## Licence

MIT. The browser is the Chromium Embedded Framework; its licence and Chromium's credits are in the folder `x3CEF`. The
title picture is set in Chakra Petch and Barlow, and the code in JetBrains Mono, all under the SIL Open Font License 1.1.
