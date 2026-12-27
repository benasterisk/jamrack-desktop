"""The JamRack app's icon (plugin/jamrack/resources/jamrack-icon.png, 512 x 512): the
JAMRACK look (warm charcoal plate, amber "JR" in the brand font Unbounded ExtraBold, a
teal power LED, two rack screws). JUCE turns the PNG into the exe's .ico (ICON_BIG of
jamrack_app in plugin/CMakeLists.txt). Run once: python plugin/jamrack/tools/make_icon.py
(needs Pillow; the PNG is in git, the build does not run this)."""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
PLUGIN = os.path.normpath(os.path.join(HERE, '..', '..'))
FONT = os.path.join(PLUGIN, 'resources', 'fonts', 'unbounded', 'Unbounded-ExtraBold.ttf')
OUT = os.path.join(PLUGIN, 'jamrack', 'resources', 'jamrack-icon.png')

S = 512
AMBER = (255, 180, 84, 255)
AMBER_HOT = (255, 217, 160, 255)
TEAL = (58, 208, 196, 255)


def main():
    img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    # the plate: a rounded square, top lighter than the bottom
    plate = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    grad = Image.new('RGBA', (S, S))
    gd = ImageDraw.Draw(grad)
    top, bottom = (44, 38, 32), (16, 13, 11)
    for y in range(S):
        t = y / (S - 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
        gd.line([(0, y), (S, y)], fill=c)
    mask = Image.new('L', (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([16, 16, S - 17, S - 17], radius=96, fill=255)
    plate.paste(grad, (0, 0), mask)
    # a soft shadow under the plate
    shadow = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle([20, 26, S - 13, S - 9], radius=96, fill=(0, 0, 0, 150))
    img = Image.alpha_composite(img, shadow.filter(ImageFilter.GaussianBlur(8)))
    img = Image.alpha_composite(img, plate)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([16, 16, S - 17, S - 17], radius=96, outline=(70, 60, 50, 255), width=4)
    # rack screws
    for x in (70, S - 70):
        d.ellipse([x - 16, 54, x + 16, 86], fill=(60, 52, 44, 255), outline=(24, 20, 17, 255), width=3)
        d.line([(x - 10, 70), (x + 10, 70)], fill=(24, 20, 17, 255), width=4)
    # the power LED, with its glow
    glow = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(glow).ellipse([S // 2 - 34, 36, S // 2 + 34, 104], fill=TEAL[:3] + (120,))
    img = Image.alpha_composite(img, glow.filter(ImageFilter.GaussianBlur(10)))
    d = ImageDraw.Draw(img)
    d.ellipse([S // 2 - 15, 55, S // 2 + 15, 85], fill=TEAL)
    # "JR", amber, with a glow
    font = ImageFont.truetype(FONT, 205)
    text = 'JR'
    box = d.textbbox((0, 0), text, font=font)
    tw, th = box[2] - box[0], box[3] - box[1]
    x = (S - tw) // 2 - box[0]
    y = 300 - th // 2 - box[1]
    halo = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(halo).text((x, y), text, font=font, fill=AMBER[:3] + (150,))
    img = Image.alpha_composite(img, halo.filter(ImageFilter.GaussianBlur(14)))
    d = ImageDraw.Draw(img)
    d.text((x, y), text, font=font, fill=AMBER)
    # a thin amber rule under the letters
    d.rounded_rectangle([120, 440, S - 120, 452], radius=6, fill=AMBER_HOT)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    img.save(OUT)
    print(OUT, img.size)
    return 0


if __name__ == '__main__':
    sys.exit(main())
