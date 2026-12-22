"""Draws the README's pictures into docs, without the game: python scripts/make-images.py <x3-brand skill> <JetBrainsMonoNL-Regular.ttf>

Build first. The pages are drawn by x3CEF itself, in the tests' stand-in for the game (x3cef_test pictures); the
backdrop behind them is a page too, not the game. Needs Pillow."""
import os, re, subprocess, sys
from PIL import Image, ImageDraw, ImageFont

BRAND, MONO = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD, DOCS = os.path.join(ROOT, 'build'), os.path.join(ROOT, 'docs')
BACK, PANEL, BLUE, TEXT, DIM, GREEN = (8, 10, 14), (15, 19, 27), (0, 140, 255), (235, 240, 248), (130, 142, 160), (126, 211, 160)
TAGLINE = 'Web pages in the game, for other mods to build on'

PAGE = '''<form>
  <input id="name">
  <button>Greet the mod</button>
</form>
<output></output>

form.onsubmit = async e => {
  e.preventDefault();
  const r = await fetch('https://hello/greet', {
    method: 'POST',
    body: JSON.stringify({name: name.value})
  });
  const {bytes, seconds} = await r.json();
  output.textContent = `Hello ${name.value}...`;
};'''
MOD = '''#include "x3cef.h"

x3cef_page("hello", "x3cef-hello-ui/index.html", 0);
x3cef_on("hello", "greet", &on_greet, NULL);

void on_greet(x3cef_call call, const char* json,
              void* user)
{
    // on your own tick: natives are fine here
    x3cef_reply(call, answer);
}'''

def brand(*arguments):
    subprocess.run([sys.executable, os.path.join(BRAND, 'scripts', 'x3brand.py'), *arguments], check=True)

def code(d, x, y, width, name, text):
    """A panel of code with the file's name on it; returns where it ends."""
    size, step = ImageFont.truetype(MONO, 17), 25
    lines = text.split('\n')
    bottom = y + 52 + step * len(lines) + 14
    d.rectangle([x, y, x + width, bottom], fill=PANEL)
    d.rectangle([x, y, x + 5, bottom], fill=BLUE)
    d.text((x + 24, y + 12), name, font=ImageFont.truetype(os.path.join(BRAND, 'assets', 'fonts', 'Barlow-SemiBold.ttf'), 22), fill=BLUE)
    for i, line in enumerate(lines):
        at = x + 24
        if at + d.textlength(line, font=size) > x + width - 12:
            raise SystemExit('too long for its panel: ' + line)
        for part in re.findall(r'//.*|"[^"]*"|\'[^\']*\'|`[^`]*`|x3cef_\w+|.', line):
            colour = DIM if part.startswith('//') else GREEN if part[0] in '"\'`' and len(part) > 1 else BLUE if part.startswith('x3cef_') else TEXT
            d.text((at, y + 50 + step * i), part, font=size, fill=colour)
            at += d.textlength(part, font=size)
    return bottom

subprocess.run([os.path.join(BUILD, 'x3cef_test.exe'), 'pictures'], cwd=BUILD, check=True)
pages, example = (Image.open(os.path.join(BUILD, f'picture-{n}.ppm')) for n in ('pages', 'example'))
raw = lambda n: os.path.join(BUILD, f'picture-{n}.png')
doc = lambda n: os.path.join(DOCS, f'x3cef-{n}.png')

pages.save(raw('pages'))
cover = Image.new('RGB', (1000, 847), (16, 23, 34))
cover.paste(pages.crop((90, 170, 830, 702)), (225, 157))  # clear of the cover's slanted edge
cover.save(raw('cover'))
brand('title', 'x3CEF', TAGLINE, doc('title'))
brand('cover', 'x3CEF', TAGLINE, doc('cover'), '--image', raw('cover'))
brand('frame', doc('pages'), '--title', 'Three mods, three pages, one browser', raw('pages'))
brand('icon', doc('icon'),  # a window, and a tag's two brackets in it
      'blue:64,96 448,96 448,352 384,416 64,416', 'black:96,176 416,176 416,340 372,384 96,384',
      'white:204,212 232,236 188,280 232,324 204,348 140,280', 'white:308,212 372,280 308,348 280,324 324,280 280,236')

card = example.crop((672, 347, 1248, 735))
high = 20 + 52 + 25 * len(PAGE.split('\n')) + 14 + 20 + 52 + 25 * len(MOD.split('\n')) + 14 + 20
page = Image.new('RGB', (1200, high), BACK)
d = ImageDraw.Draw(page)
end = code(d, 20, 20, 570, 'the page', PAGE)
code(d, 20, end + 20, 570, 'the mod', MOD)
page.paste(card, (610, (high - card.height) // 2))
page.save(raw('code'))
brand('frame', doc('code'), '--title', 'What you write, and what it shows', raw('code'))
