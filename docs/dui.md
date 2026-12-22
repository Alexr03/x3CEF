# Pages on screens in the world (FiveM's DUI): what is known

Looked into on 2026-12-22, for build 1.0.2.1 under Vodka 0.8.1. Read from the executable, the native lists of VISE
(rage.tools' names) and ScriptHook VI, and Vodka's source. A still picture on televisions has been **seen in the game**
(2026-12-22); live pages (`src\screens.cpp`) are built and tested against stand-ins, and **not yet seen in the game**.

FiveM makes a page into a texture of the game's (`CREATE_DUI`, `CREATE_RUNTIME_TEXTURE_FROM_DUI_HANDLE`). A mod then
draws that texture as a sprite on a prop's screen, or puts it in place of one of the game's own textures.

## 1. The game's screens on props

The game has natives for this. Names are guesses by others; the addresses are the handlers'.

| Native | Address | Arguments |
| --- | --- | --- |
| `_ALLOCATE_RENDER_TARGET` | `0x3C052D0` | int, int, int format, bool -> id. The phone's is 512 x 512 in format `0x1C` (RGBA8); width, then height, by the code. The fourth argument 0 takes an id from a pool |
| `_UPDATE_RENDER_TARGET_ON_ENTITY` | `0x3C17F90` | entity, slot (0 to 3), id (-1 takes it away). Does nothing for a model without a screen |
| `_GET_ENTITY_RENDER_TARGET_ID` | `0x3C1AB20` | entity, int -> id |
| `SET_TEXT_RENDER_ID` | `0x44C3F40` | id: what is drawn next goes there |
| `_DRAW_SPRITE_WITH_UV` | `0x3C07D40` | texture, dictionary (in this order in the code, whatever the native lists say), x, y, w, h, heading, r, g, b, a, u0, v0, u1, v1 |
| `_DEALLOCATE_RENDER_TARGET` | `0x3C06EF0` | id |

The code behind the ones for allocating, choosing the target, the entity and sprites is there (this build has natives
that are empty). A prop shows a target only if its model has a material for one: televisions, the phone and the like.

Seen in the game with a 512 x 512 target, fourth argument 0, bound to each model's slot 0:

- `prop_am_tv_02a`, `02b`, `03a` and `03b` show the whole target. `01a` shows the part from 25 % to 81 % of its height,
  `04b` the lowest 56 %: measured from a picture, and in `kAreas`.
- `prop_am_tv_02d` and `04a` stay dark, though the game takes the target and names it when asked. Why is not known.
- `_0xDFBDBA6EC647BCFA`, taken for "is ready", says 0 even where the picture shows.
- Models with a screen, by the game's own count: those, `prop_am_tv_05a`, `07a`, `08b`, `10a`, `11a`,
  `prop_am_monitor_crt_01a`, `prop_am_monitor_lcd_01a`, `01d`, `01g`. Without: `prop_am_tv_menu_01a` and the six
  `le_screen_*` tried.

## 2. A texture of ours

- **A new texture.** The game's loader for pictures in memory (its photo gallery) takes a PNG, JPEG or DDS and registers
  a dictionary under a name we choose, which sprites can use. ScriptHook VI has done this under Vodka
  (`src/games/gta6/vi_ui_texture.h`, GPL-3.0: facts only). It takes a few frames for each picture.
- **New pixels in it.** The game locks a texture (`tex_lock`, `0x5121690`), writes and unlocks it (`tex_unlock`,
  `0x4E8ABE0`). At the unlock of a write lock Vodka sends the whole texture to the card. The sprite's lookup
  (`0x44FB010`, dictionary and name -> texture) gives the texture to lock. The lock is 64 bytes: `+0x30` the texture,
  `+0x38` the level, `+0x3C` the mode (2 writes); it answers with the memory at `+0` and the row length at `+8`.
- **Its order.** The memory is in the console's tiled order. x3CEF does not compute it: the first picture it gives the
  loader has a number for each pixel, and reading the texture back shows where each has gone. The browser then paints in
  that order, and the game's side only copies.
- **Not this way:** copying straight into Vodka's own Direct3D texture is quicker, but Vodka moves, pools and drops its
  textures as it likes, and tells mods nothing of it.

## 3. The page

Each screen is a browser of its own in the browser process, with its own size, painted into ordinary memory
(`OnPaint`), so the pixels are where the game's processor can take them. 1280 x 720 is 3.7 MB for each change.

## What it asks of x3CEF

Pages over the game need no address of the game's; this does. It must stand apart: on another build the screens are off
and everything else works. It also needs a tick on the game's script thread, as x3GPS and x3Inferno have.

## What is left

- One run in the game: `research\screentest` (`--target x3cef-screentest`), `x3cef_screentest` in x3Console. It borrows
  ViceHook's script thread and object spawning, which x3CEF itself does not lean on. Read `x3cef.log` first: it says
  whether the texture was made and its order understood.
- Mouse and sound: FiveM's `SEND_DUI_MOUSE_*`, and sound that comes from the screen's place.
- Putting a page in place of one of the game's textures by name (`ADD_REPLACE_TEXTURE`), for billboards and shop signs,
  which have no target of their own. Not looked for yet.
