#!/usr/bin/env python3
# Renders the handheld button glyphs in src/platform/button_glyphs from Kenney's
# Input Prompts (CC0, https://kenney.nl/assets/input-prompts) vector icons, drawn
# like the game's own picture-font buttons: white body, steel-blue rim, black
# outline and a dark symbol. Needs ImageMagick 7.
# Usage: tools/make-button-glyphs.py KENNEY_INPUT_PROMPTS_DIR OUTPUT_DIR
import subprocess
import sys
from pathlib import Path

SCALE = 8
OUTLINE = 1.6
RIM = (169, 195, 207)
SYMBOL = (51, 51, 51)
TALK_RIM = (170, 170, 170)
TALK_SYMBOL = (102, 102, 102)

DECK = 'Steam Deck/Vector/steamdeck_'
# name: (icon, canvas, box (x, y, width, height) including the outline)
GLYPHS = {
    'a': (DECK + 'button_a.svg', (34, 35), (3, 5, 28, 28)),
    'b': (DECK + 'button_b.svg', (34, 35), (3, 5, 28, 28)),
    'x': (DECK + 'button_x.svg', (34, 35), (3, 5, 28, 28)),
    'y': (DECK + 'button_y.svg', (34, 35), (3, 5, 28, 28)),
    'l1': (DECK + 'button_l1.svg', (34, 35), (3, 6, 28, 26)),
    'r1': (DECK + 'button_r1.svg', (34, 35), (3, 6, 28, 26)),
    'l2': (DECK + 'button_l2.svg', (34, 35), (3, 6, 28, 26)),
    'r2': (DECK + 'button_r2.svg', (34, 35), (3, 6, 28, 26)),
    'start': (DECK + 'button_options.svg', (34, 35), (3, 6, 28, 26)),
    'stick_l': (DECK + 'stick_l.svg', (34, 35), (3, 4, 29, 29)),
    'stick_r': (DECK + 'stick_r.svg', (34, 35), (3, 4, 29, 29)),
    'dpad': (DECK + 'dpad.svg', (34, 35), (4, 6, 26, 26)),
}
# The talk icon shows the jump button, whichever it is.
TALK = {}
for button in ('a', 'b', 'x', 'y', 'l1', 'r1', 'l2', 'r2'):
    TALK['talk_%s_48' % button] = (DECK + 'button_%s.svg' % button, (48, 48), (4, 4, 40, 40), True)
    TALK['talk_%s_40' % button] = (DECK + 'button_%s.svg' % button, (40, 40), (2, 2, 36, 36), False)


def magick(args, data=None):
    return subprocess.run(['magick', *args], input=data, stdout=subprocess.PIPE, check=True).stdout


def read_pgm(data):
    fields, at = [], 0
    while len(fields) < 4:
        while data[at:at + 1].isspace():
            at += 1
        end = at
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[at:end])
        at = end
    width, height = int(fields[1]), int(fields[2])
    return width, height, list(data[at + 1:at + 1 + width * height])


def pgm(width, height, values):
    return b'P5\n%d %d\n255\n' % (width, height) + bytes(values)


def filtered(width, height, values, *ops):
    return read_pgm(magick(['pgm:-', *ops, '-depth', '8', 'pgm:-'], pgm(width, height, values)))[2]


def shape(icon, canvas, box):
    """Kenney's filled icon (body with the symbol cut out) placed in the box at SCALE."""
    width, height = canvas[0] * SCALE, canvas[1] * SCALE
    inset = round(OUTLINE * SCALE)
    fit = (box[2] * SCALE - 2 * inset, box[3] * SCALE - 2 * inset)
    w, h, art = read_pgm(magick(['-background', 'none', '-density', '1200', str(icon), '-alpha', 'extract',
                                 '-trim', '+repage', '-resize', '%dx%d' % fit, '-depth', '8', 'pgm:-']))
    left = box[0] * SCALE + inset + (fit[0] - w) // 2
    top = box[1] * SCALE + inset + (fit[1] - h) // 2
    values = [0] * (width * height)
    for y in range(h):
        values[(top + y) * width + left:(top + y) * width + left + w] = art[y * w:(y + 1) * w]
    return width, height, values


def render(icon, canvas, box, rim, symbol, shadow=False):
    width, height, art = shape(icon, canvas, box)
    # Holes: empty pixels the outside flood fill does not reach.
    holes = filtered(width, height, art, '-threshold', '50%', '-negate', '-fill', 'black',
                     '-draw', 'color 0,0 floodfill')
    holes = filtered(width, height, holes, '-morphology', 'Dilate', 'Disk:2')
    body = [max(a, h) for a, h in zip(art, holes)]
    outline = filtered(width, height, body, '-morphology', 'Dilate', 'Disk:%d' % round(OUTLINE * SCALE))
    core = filtered(width, height, body, '-morphology', 'Erode', 'Disk:%d' % round(1.2 * SCALE),
                    '-blur', '0x%d' % SCALE)
    inside = [i for i, v in enumerate(body) if v > 127]
    xs, ys = [i % width for i in inside], [i // width for i in inside]
    cx, cy = (min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2
    radius = max(max(xs) - min(xs), max(ys) - min(ys)) / 2
    offset = 3 * SCALE
    pixels = bytearray(width * height * 4)
    for i in range(width * height):
        o, b, c = outline[i] / 255, body[i] / 255, core[i] / 255
        s = (1 - art[i] / 255) * holes[i] / 255
        # The game's buttons are lit from the upper right and shade towards the lower left.
        toward = ((cx - i % width) + (i // width - cy)) / (radius * 1.4142)
        gloss = min(1.0, max(0.0, (toward - 0.15) / 0.85)) ** 2 * 0.8
        c = min(c, 1 - gloss)
        colour = [r + (255 - r) * c for r in rim]
        colour = [v + (t - v) * s for v, t in zip(colour, symbol)]
        alpha = o
        rgb = [v * b for v in colour]  # black outline under the body
        if shadow and alpha < 1:
            x, y = i % width, i // width
            if x >= offset and y >= offset:
                cast = outline[(y - offset) * width + x - offset] / 255 * 0x44 / 255
                rgb = [v * alpha / (alpha + cast * (1 - alpha)) if alpha + cast * (1 - alpha) else 0 for v in rgb]
                alpha = alpha + cast * (1 - alpha)
        pixels[4 * i:4 * i + 4] = bytes([round(min(255, v)) for v in rgb] + [round(alpha * 255)])
    header = b'P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n' % (width, height)
    return magick(['pam:-', '-filter', 'box', '-resize', '%dx%d!' % canvas, '-depth', '8', 'pam:-'],
                  header + bytes(pixels))


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: make-button-glyphs.py KENNEY_INPUT_PROMPTS_DIR OUTPUT_DIR')
    source, output = Path(sys.argv[1]), Path(sys.argv[2])
    output.mkdir(parents=True, exist_ok=True)
    for name, (icon, canvas, box) in GLYPHS.items():
        (output / (name + '.pam')).write_bytes(render(source / icon, canvas, box, RIM, SYMBOL))
    for name, (icon, canvas, box, shadow) in TALK.items():
        image = render(source / icon, canvas, box, TALK_RIM, TALK_SYMBOL, shadow)
        (output / (name + '.pam')).write_bytes(magick(['pam:-', '-colorspace', 'gray', '-type', 'GrayscaleAlpha',
                                                       'pam:-'], image))


if __name__ == '__main__':
    main()
