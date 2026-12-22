# How x3CEF works

- `src\core.cpp`: the interface of `x3cef.h`, the browser process, and the messages between them (two pipes; `src\shared.hpp`).
- `src\draw.cpp`, `src\frame_hook.hpp`: the newest picture of the pages, and the cursor, drawn into each frame the game presents.
- `src\input.cpp`: keyboard and mouse for the page in front, and away from the game.
- `src\browser.cpp`: Chromium (CEF), off screen, in a sandboxed process of its own that ends with the game. One page holds an
  iframe for each mod's. What a page may load is decided in one place, `answer()`.

## Tests

The tests are a game of their own with a window that is never shown; no key or click touches the desktop.
`x3cef_test sdr 65` also runs at 3440x1440 for 65 seconds, for the costs in `x3cef.log`. `sdr` and `hdr10` check that the
browser connects to nothing while no page has `X3CEF_NETWORK`.

- A 10-bit picture is taken to be HDR10, as the runner's is.
- The page is drawn on every swap chain the game presents. With DLSS frame generation the game's own is enough.
