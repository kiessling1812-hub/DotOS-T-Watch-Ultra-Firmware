import random
GOLD = "#C8A24A"
# Original glyphs in the spirit of elvish calligraphy (stem + bows + marks),
# NOT a copy of any inscription. Local coords: baseline y=0, up negative.
# x-height 8, ascender to -17, descender to +7. Returns (path, advance).
G = {
 # stem with a descender and one bow on the right
 'stem_bow':   ("M1 -8 C 0.5 -1 0 5 -2 11.5 M0.8 -7 C 6 -10 8 -3 1 -1.5", 8),
 # tall stem (ascender) with one bow
 'tall_bow':   ("M2 -17 C 1.5 -10 1 -4 0 0 M1.4 -7.5 C 6.5 -10 8 -3 0.6 -1.2", 8),
 # stem with descender and two bows
 'stem_bow2':  ("M1 -8 C 0.5 -1 0 5 -2 11.5 M0.8 -7 C 5 -10 6.5 -3 1 -1.5 M5 -7.5 C 10 -10 11.5 -3 4.6 -1.5", 12),
 # open arch without a stem (like a small 'n'), and its double
 'arch':       ("M0 0 C 0 -6 1.5 -8.5 4 -8.5 C 6.5 -8.5 7 -4 6.5 0", 9),
 'arch2':      ("M0 0 C 0 -6 1.5 -8.5 4 -8.5 C 6.5 -8.5 6.5 -4 6.3 -0.5 M6.3 -4 C 7 -8 9 -8.8 10.5 -8.3 C 12.5 -7.5 12.5 -3 12 0", 14),
 # hooked letter dropping below the line, with a small return curl
 'hook':       ("M0 -8 C 6 -10 7.5 0 3.5 5 C 1.5 8 0 10.5 -2.5 12", 8),
 # small closed curl on the line (a carrier-like sign)
 'curl':       ("M0 -1 C 0.5 -7 6 -8.5 6 -4 C 6 -0.5 2.5 0 2 -3", 8),
}
# word ending: long rising tail that curls back (like the ends of the sample)
TAIL = ("M0 -2 C 4 -1 7 -6 9 -11 C 10.5 -14.5 13.5 -14 13 -11 C 12.5 -9 10 -9.5 10.5 -11", 15)
LEAD = "M-12 -3 C -9 -6 -6 -1 -3 -3 C -1.5 -4 -0.5 -4 0 -3"

def tehta(kind, a):
    if kind == 'curl':  return f"M{a-2.5} -11.5 C {a-1} -16 {a+4} -15.5 {a+3} -12.5 C {a+2} -10.5 {a} -11.5 {a+0.5} -13"
    if kind == 'tilde': return f"M{a-4} -12 C {a-2} -15.5 {a+0.5} -10 {a+3.5} -13.5"
    if kind == 'acute': return f"M{a-1} -11.5 C {a+0.5} -13 {a+1.5} -14 {a+3} -16"
    if kind == 'wave':  return f"M{a-5} -13 C {a-3} -16 {a-1} -10 {a+1} -13 C {a+3} -16 {a+5} -11 {a+6} -13"
    return ""
DOTKINDS = {'dot': [(0, -12.5)], 'three': [(-2.2, -11.8), (2.2, -11.8), (0, -14.8)]}

def build(seed, words, per_word=(3, 6), gap=8):
    rng = random.Random(seed)
    paths, dots, x = [], [], 0.0
    paths.append((LEAD, 0.0))
    for wi in range(words):
        for _ in range(rng.randint(*per_word)):
            name = rng.choice(['stem_bow', 'stem_bow', 'tall_bow', 'stem_bow2', 'arch', 'arch2', 'hook', 'curl', 'tall_bow'])
            d, w = G[name]
            paths.append((d, x))
            if not name.startswith('tall') and rng.random() < 0.5:
                k = rng.choice(['curl', 'tilde', 'acute', 'wave', 'dot', 'three', 'curl'])
                a = w / 2 + 1.5
                if k in DOTKINDS: dots += [(x + a + dx, dy) for dx, dy in DOTKINDS[k]]
                else: paths.append((tehta(k, a), x))
            x += w + 1.5
        d, w = TAIL
        paths.append((d, x)); x += w + gap
    return paths, dots, x - gap

# ---------------------------------------------------------------------------
# Render the line for the watch: white strokes on black at SS x size, shrink
# with a box filter, keep the brightness as an 8-bit alpha mask.
import os, subprocess, sys, tempfile
from PIL import Image

SEED, WORDS, SCALE, SKEW, SS = 11, 4, 1.1, -16, 4
EDGE = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"

def svg_white(scale):
    paths, dots, w = build(SEED, WORDS, (3, 6))
    W = int(round((w + 30) * scale)); H = int(round(36 * scale))
    layers = ''.join(''.join(f'<path d="{d}" transform="translate({x + o:.2f} {-o:.2f})"></path>' for d, x in paths)
                     for o in (0.0, 0.4, 0.8, 1.2, 1.6))
    dotsvg = ''.join(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="1.1" stroke="none" fill="#fff"></circle>' for x, y in dots)
    g = (f'<g transform="translate({16*scale:.2f} {19*scale:.2f}) scale({scale}) skewX({SKEW})" fill="none" '
         f'stroke="#fff" stroke-width="0.75" stroke-linecap="round" stroke-linejoin="round">{layers}{dotsvg}</g>')
    return f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" style="display:block">{g}</svg>', W, H

def main(out_h):
    _, W, H = svg_white(SCALE)
    big, BW, BH = svg_white(SCALE * SS)
    tmp = tempfile.mkdtemp()
    html = os.path.join(tmp, 'r.html'); png = os.path.join(tmp, 'r.png')
    open(html, 'w').write(f'<html><body style="margin:0;background:#000">{big}</body></html>')
    subprocess.run([EDGE, '--headless', '--disable-gpu', '--hide-scrollbars',
                    f'--window-size={BW},{BH}', f'--screenshot={png}', 'file:///' + html.replace('\\', '/')],
                   check=True, capture_output=True)
    im = Image.open(png).convert('L').crop((0, 0, BW, BH)).resize((W, H), Image.BOX)
    px = list(im.getdata())
    # trim empty columns/rows so the image is only as big as the ink
    cols = [x for x in range(W) if any(px[y * W + x] > 8 for y in range(H))]
    rows = [y for y in range(H) if any(px[y * W + x] > 8 for x in range(W))]
    x0, x1, y0, y1 = cols[0], cols[-1] + 1, rows[0], rows[-1] + 1
    im = im.crop((x0, y0, x1, y1)); W, H = im.size; px = list(im.getdata())
    lines = [', '.join(f'{v:3d}' for v in px[i:i + 24]) for i in range(0, len(px), 24)]
    with open(out_h, 'w', newline='\n') as f:
        f.write('// Generated by tools/gen_aod_runes.py - do not edit by hand.\n')
        f.write('// Rune line for the Always On face: an original elvish-style cursive,\n')
        f.write('// 8-bit alpha (0 = clear, 255 = full ink), row by row.\n#pragma once\n#include <stdint.h>\n\n')
        f.write(f'static constexpr int AOD_RUNES_W = {W};\nstatic constexpr int AOD_RUNES_H = {H};\n')
        f.write('static const uint8_t kAodRunesA8[AOD_RUNES_W * AOD_RUNES_H] = {\n')
        f.write(',\n'.join('    ' + l for l in lines) + '\n};\n')
    im.save(os.path.splitext(out_h)[0] + '_preview.png')
    print(out_h, W, 'x', H, '=', W * H, 'bytes')

if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'src', 'aod_runes.h'))
