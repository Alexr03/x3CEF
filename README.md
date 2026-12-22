# x3CEF

Web pages in GTA VI, for other mods to build their interfaces with, in the way of FiveM's NUI. Players install it because
another mod needs it; alone it shows nothing and does not even start its browser.

To make a page, read [the guide](docs/guide.md) and copy `include\x3cef.h`; `examples\hello\` is a whole mod with one.

Seen working in the game on 2026-12-22 with the example mod, at 3440x1440 with HDR10 and DLSS frame generation on (Vodka).
Only the example has run there; the rest is tested outside the game.

## How it works

- `src\core.cpp`: the interface of `x3cef.h`, the browser process, and the messages between them (two pipes; `src\shared.hpp`).
- `src\draw.cpp`, `src\frame_hook.hpp`: the newest picture of the pages, and the cursor, drawn into each frame the game presents.
- `src\input.cpp`: keyboard and mouse for the page in front, and away from the game.
- `src\browser.cpp`: Chromium (CEF), off screen, in a sandboxed process of its own that ends with the game. One page holds an
  iframe for each mod's. What a page may load is decided in one place, `answer()`.

## Build

Unpack CEF 156.0.35 (windows64, minimal) into `Projects\_ext_libs\cef\x`, or name its folder with `-DCEF_ROOT=`.

    cmake -B build -A x64
    cmake --build build --config Release
    cd build && ctest -C Release

`build\mods` then holds what goes in the mods folder: `x3CEF.dll` and the folder `x3CEF`.
The tests are a game of their own with a window that is never shown; no key or click touches the desktop.
`x3cef_test sdr 65` also runs at 3440x1440 for 65 seconds, for the costs in `x3cef.log`.

## Known limits

- The browser is large: about 340 MB on disk.
- Without `X3CEF_NETWORK` the browser connects to nothing, Chromium's own calls included; `sdr` and `hdr10` check that.
  While any page has it, Chromium may also make a call of its own to google.com.
- Pages on textures in the world (FiveM's DUI) are not there: they need the game's textures to be found first.
- A 10-bit picture is taken to be HDR10, as the runner's is.
- The page is drawn on every swap chain the game presents. With DLSS frame generation the game's own is enough.
