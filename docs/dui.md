# Pages on screens in the world (FiveM's DUI): what is known

Looked into on 2026-12-22, for build 1.0.2.1 under Vodka 0.8.1. Read from the executable, the native lists of VISE
(rage.tools' names) and ScriptHook VI, and Vodka's source. A still picture on televisions has been **seen in the game**
(2026-12-22), and so have live pages (`src\screens.cpp`): a web site on televisions, walked up to and used with the mouse
and the keyboard, whole on each model since every page has a target of its own (section 1). After dark they are far too
dark: section 4.

FiveM makes a page into a texture of the game's (`CREATE_DUI`, `CREATE_RUNTIME_TEXTURE_FROM_DUI_HANDLE`). A mod then
draws that texture as a sprite on a prop's screen, or puts it in place of one of the game's own textures.

## 1. The game's screens on props

The game has natives for this. Names are guesses by others; the addresses are the handlers'.

| Native | Address | Arguments |
| --- | --- | --- |
| `_ALLOCATE_RENDER_TARGET` | `0x3C052D0` | int, int, int format, bool -> id. The phone's is 512 x 512 in format `0x1C` (RGBA8); width, then height, by the code. The fourth argument picks a slot, see below |
| `_UPDATE_RENDER_TARGET_ON_ENTITY` | `0x3C17F90` | entity, slot (0 to 3), id (-1 takes it away). Does nothing for a model without a screen |
| `_GET_ENTITY_RENDER_TARGET_ID` | `0x3C1AB20` | entity, int -> id |
| `SET_TEXT_RENDER_ID` | `0x44C3F40` | id: what is drawn next goes there |
| `_DRAW_SPRITE_WITH_UV` | `0x3C07D40` | texture, dictionary (in this order in the code, whatever the native lists say), x, y, w, h, heading, r, g, b, a, u0, v0, u1, v1 |
| `_DEALLOCATE_RENDER_TARGET` | `0x3C06EF0` | id |

The code behind the ones for allocating, choosing the target, the entity and sprites is there (this build has natives
that are empty). A prop shows a target only if its model has a material for one: televisions, the phone and the like.

**A target's slot.** An id is a slot's number + 35. The native has two: 0 (id 35) if the fourth argument is not 0, else the
word at `0x765F6A8`, always 32732 (id 32767). So all targets made with 0 are one, and what is drawn for one model is drawn
over the others': that split the page. The game's own targets have slots from 4 to 396, in fours: a freed one from a ring
(`0x765F6AC`), or a new one from the word at `0x765F6AA` (32 in a running game), under the lock at `0x7663CC0`. x3CEF
takes a new one the same way, puts its number in the native's word for the one call, and keeps it to use again: the game does
not take back a slot of the native's kind. With none left it falls back to the shared one, and `x3cef.log` says so.

Seen in the game with a 512 x 512 target, fourth argument 0, bound to each model's slot 0:

- `prop_am_tv_02a`, `02b`, `03a` and `03b` show the whole target. `01a` shows the part from 25 % to 81 % of its height,
  `04b` the lowest 56 %: measured from a picture, and in `kAreas`.
- `prop_am_tv_02d` and `04a` stay dark, and will: which of a model's materials take the picture is in a record of the model's
  (kind 34; four pairs from `+0x18`, 16 bytes apart: material, setting, 1 if there is one). `02d`'s record names none,
  `04a`'s only the glass. Those that work name the panel behind the glass, and the glass. Read from a running game.
- `_0xDFBDBA6EC647BCFA`, taken for "is ready", says 0 even where the picture shows.
- Models with a screen, by the game's own count: those, `prop_am_tv_05a`, `07a`, `08b`, `10a`, `11a`,
  `prop_am_monitor_crt_01a`, `prop_am_monitor_lcd_01a`, `01d`, `01g`. Without: `prop_am_tv_menu_01a` and the six
  `le_screen_*` tried.

## 2. A texture of ours

- **A new texture.** The game's loader for pictures in memory (its photo gallery) takes a PNG, JPEG or DDS and registers
  a dictionary under a name we choose, which sprites can use. ScriptHook VI has done this under Vodka
  (`src/games/gta6/vi_ui_texture.h`, GPL-3.0: facts only). It takes a few frames for each picture.
- **New pixels in it.** The game locks a texture (`tex_lock`, `0x5121690`), writes and unlocks it (`tex_unlock`,
  `0x4E8ABE0`). At the unlock of a write lock Vodka sends the whole texture to the card. The lock is 64 bytes: `+0x30`
  the texture, `+0x38` the level, `+0x3C` the mode (2 writes); it answers with the memory at `+0`, the row length at `+8`
  and the size at `+0x18`.
- **A loaded picture cannot be locked.** The loader makes its texture over memory of its own (`+0x18` of the texture) with
  no Direct3D resource (`+0x20` is null), and the lock calls that resource: it faults. This is why the first run was blank.
- **One that can.** For the planes of its videos (`0x33A63C7`) the game calls the same function as the loader
  (`0x5204E60`), but with 3 for the kind of memory and 1 for the seventh argument, which gives the texture a resource. With 0
  in byte 8 of the description its pixels lie in rows. x3CEF makes one like that (format 28, RGBA8).
- **Its name.** x3CEF gives the loader a black picture, finds the dictionary the loader registered for it (the lookup's own
  tables, `0x3C2B660`), and puts its texture in that one's place; before the picture is released it puts the first back.
- **Not this way:** copying straight into Vodka's own Direct3D texture is quicker, but Vodka moves, pools and drops its
  textures as it likes, and tells mods nothing of it.

## 3. The page

Each screen is a browser of its own in the browser process, with its own size, painted into ordinary memory
(`OnPaint`), so the pixels are where the game's processor can take them. 1280 x 720 is 3.7 MB for each change.

## 4. Using it

**Brightness.** A television's page gives off no light. In sun it is about three times too bright, so what goes on a prop is
drawn at 160 of 255 (`kOnProps`); at dusk, measured from a picture, it is as dark as a shirt beside it, and a lit sign is
about a hundred times brighter. Its panel has the ordinary material of any prop, with no setting for light. The game's lit
screens are panels of their own, models named `le_screen_*` ("le" also names its lamps' bulbs and tubes), whose material
has one (`0x5EEBED48`: 6 to 666 on the lamps looked at).

**How the game does it**, read from the running game in the Rusty Anchor, a bar with televisions on: the televisions are the
same `prop_am_tv_03b` and `04a`, and two centimetres or less in front of the glass of each stands a `le_screen_tv_16x9_02a`
or `_03a`, a prop of its own, 0.532 x 0.298 m, turned up from lying on its back and scaled to the glass (1.83 for the
`03b`, 2.32 for the `04a`). That model does take a picture: its record names material 0 and setting 6, `EmissiveTexture`.
Each panel had materials of its own (`0x953A00` makes the copy), with a 1280 x 720 picture, the same on all of them, in
that one place; the light stayed at the model's 1.

**How x3CEF does it.** A script's bind to such a panel is ignored: the `le_screen_*` are not on the game's list of 389 models
that take a picture that way. A picture put in the panel's own materials from the script tick does not last either: for every
frame, on a thread of its own, the game makes what it draws of the panel anew, through function `0x158` of the drawn thing's
table (`0x35A1BD0` for props of a script, `0x9536B0` for those of the map), and drops the copy. So x3CEF gives each panel
with a page a table of its own, a copy in which that one function first calls the game's and then puts the page in
`EmissiveTexture` (`0xAD65ABA5`). No code is changed, every panel can show another page, and when the page is taken off the
panel has its table back and the game's own channel comes back by itself. The picture is sRGB (format 29): with 28 the dark
parts came out grey.

**Its light.** With the same material a panel put up by a script comes out far dimmer than one of the map's; why is not
known. `emissiveMultiplier` (`0x5EEBED48`) is set to 2.5 on the first and 0.1 on the second, so that a white page is about as
bright on both and its text can be read (judged from pictures, in the Rusty Anchor at 23:00).
By day the game's exposure makes those far too dark, so from 08:00 to 18:00 they are 3 and 8 times as much, with an hour's
change on either side (pictures at 5, 6, 7, 8, 13, 18, 19 and 20 in the same bar).

**The game's own televisions.** `GET_CLOSEST_OBJECT_OF_TYPE` finds no prop that is part of the map, so
`x3cef_screens_near` goes through the game's list of props (`0xABBE7E0`) for models that take a picture. A panel of the map
leads to its television (`0x953850`), and `x3cef_screen_put` on a television that has one puts the page there and returns 2.

All of this was seen in the game on 2026-12-22 and 23: three spawned televisions and five of the bar's, each lit, with E and
Esc, and the bar's channel back afterwards. `le_screen_blank_16x9` names no material and takes no picture. A lamp in front
of the television (`DRAW_LIGHT_WITH_RANGE`) leaves a white spot on the glass.

**Fitting it**: `x3cef_screen_fit` reads the television's glass from its model: the mesh (`+0x50` of the drawable) lists its
parts, each with a material's number and a box, and the record that says which materials take a picture names the glass
first. It agrees with where the game puts its own on the `03b` to 4 mm. `prop_am_tv_02b` hangs from a ceiling and leans
forward 0.18; the box gives how far, not which way. It tells nothing until the television has been in view, so ask each
tick until it does. The panel fits at 0.99 x min(width / 0.532, height / 0.298) times its size, 0.004 + 0.01 x that size out
from the glass, turned up by pi/2 plus the lean; further in, the glass shows through it.

`x3cef_focus` gives a screen the keyboard and the mouse; the cursor is drawn into its picture, and Esc lets go. Bringing the
camera there is the mod's part, as `research\screentest` does it: a camera of type `DEFAULT_SCRIPTED_CAMERA` (Kerosene's
recipe), moved from the player's view to a point in front of the model, whose size `GET_MODEL_DIMENSIONS` tells. Headings
and `SET_CAM_ROT` are radians in this build (the code takes their sine as they come); the angle of view is in degrees.

## What it asks of x3CEF

Pages over the game need no address of the game's; this does. It must stand apart: on another build the screens are off
and everything else works. It also needs a tick on the game's script thread, as x3GPS and x3Inferno have.

## What is left

- Another run in the game: `research\screentest` (`--target x3cef-screentest`), `x3cef_screentest` in x3Console, with an address
  for a web site. It borrows ViceHook's script thread and object spawning, which x3CEF itself does not lean on. Read
  `x3cef.log` first: "texture ready", then "first picture".
- The map's own panels pulse: a page on one brightens and dims with the cuts of the show it replaced (white from about 155 to
  252 of 255), where a script's panel holds still. No number in the panel's, its television's or its drawn thing's data
  follows it.
- Sound that comes from the screen's place, and a `<select>`'s open list, which is not drawn on a screen.
- Putting a page in place of one of the game's textures by name (`ADD_REPLACE_TEXTURE`), for billboards and shop signs,
  which have no target of their own. Not looked for yet.
