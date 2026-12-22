# Pages on screens in the world (FiveM's DUI): what is known

Looked into on 2026-12-22, for build 1.0.2.1 under Vodka 0.8.1. Read from the executable, the native lists of VISE
(rage.tools' names) and ScriptHook VI, and Vodka's source. **Nothing here has been run in the game.**

FiveM makes a page into a texture of the game's (`CREATE_DUI`, `CREATE_RUNTIME_TEXTURE_FROM_DUI_HANDLE`). A mod then
draws that texture as a sprite on a prop's screen, or puts it in place of one of the game's own textures.

## 1. The game's screens on props

The game has natives for this. Names are guesses by others; the addresses are the handlers'.

| Native | Address | Arguments |
| --- | --- | --- |
| `_ALLOCATE_RENDER_TARGET` | `0x3C052D0` | int, int, int format, bool -> id. The phone's is 512 x 512 in format `0x1C` (RGBA8); in which order width and height go is not known |
| `_UPDATE_RENDER_TARGET_ON_ENTITY` | `0x3C17F90` | entity, slot (0 to 3), id (-1 takes it away). Does nothing for a model without a screen |
| `_GET_ENTITY_RENDER_TARGET_ID` | `0x3C1AB20` | entity, int -> id |
| `SET_TEXT_RENDER_ID` | `0x44C3F40` | id: what is drawn next goes there |
| `_DRAW_SPRITE_WITH_UV` | `0x3C07D40` | texture, dictionary (in this order in the code, whatever the native lists say), x, y, w, h, heading, r, g, b, a, u0, v0, u1, v1 |
| `_DEALLOCATE_RENDER_TARGET` | `0x3C06EF0` | id |

The code behind the ones for allocating, choosing the target, the entity and sprites is there (this build has natives
that are empty). A prop shows a target only if its model has a material for one: televisions, the phone and the like.

## 2. A texture of ours

- **A new texture.** The game's loader for pictures in memory (its photo gallery) takes a PNG, JPEG or DDS and registers
  a dictionary under a name we choose, which sprites can use. ScriptHook VI has done this under Vodka
  (`src/games/gta6/vi_ui_texture.h`, GPL-3.0: facts only). It takes a few frames for each picture.
- **New pixels in it.** The game locks a texture (`tex_lock`, `0x5121690`), writes and unlocks it (`tex_unlock`,
  `0x4E8ABE0`). At the unlock of a write lock Vodka sends the whole texture to the card. The sprite's lookup
  (`0x44FB010`, dictionary and name -> texture) gives the texture to lock. The lock is 64 bytes: `+0x30` the texture,
  `+0x38` the level, `+0x3C` the mode (2 writes); it answers with the memory at `+0` and the row length at `+8`.
- **Open:** the memory may be in the console's tiled order and not in rows. Then the page must be tiled first.
- **Not this way:** copying straight into Vodka's own Direct3D texture is quicker, but Vodka moves, pools and drops its
  textures as it likes, and tells mods nothing of it.

## 3. The page

Each screen is a browser of its own in the browser process, with its own size, painted into ordinary memory
(`OnPaint`), so the pixels are where the game's processor can take them. 1280 x 720 is 3.7 MB for each change.

## What it asks of x3CEF

Pages over the game need no address of the game's; this does. It must stand apart: on another build the screens are off
and everything else works. It also needs a tick on the game's script thread, as x3GPS and x3Inferno have.

## Order of work

1. A still picture on a television: allocate, bind, sprite. This settles section 1 and needs the game.
   Built, not yet run in the game: `research\dui-tv` (`--target x3cef-tv`). It borrows ViceHook's script thread and
   object spawning, which x3CEF itself will not lean on.
2. A page, by the slow way: two textures by turns, each new picture through the loader. A few pictures a second.
3. The lock, for smooth pages. Settles the tiled order.
4. The interface: make, remove, send, mouse and sound, as FiveM's `CREATE_DUI`, `SEND_DUI_MESSAGE`, `SEND_DUI_MOUSE_*`.

Not looked for yet: putting a page in place of one of the game's textures by name (`ADD_REPLACE_TEXTURE`), for
billboards and shop signs, which have no target of their own.
