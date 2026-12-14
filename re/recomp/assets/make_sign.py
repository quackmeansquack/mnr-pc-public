"""Draw the ModSpot booth sign "COMMUNITY / HOT LAPS" (original art, in the style of the game's booth signs).
Output: a 512x512 image, the whole sign panel, like the game's AI_COI_*_D sign textures.
make_sign.py <out.png> [line1] [line2]
Needs Pillow and the Impact font (Windows). To remake the game's copy (host.c embeds it, see "Texture patches"):
  python make_sign.py sign_community_hot_laps.png
  python dxt1_encode.py sign_community_hot_laps.png sign_community_hot_laps.dxt1"""
import math, sys, random
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageChops

W = H = 512
out = sys.argv[1]
line1 = sys.argv[2] if len(sys.argv) > 2 else "COMMUNITY"
line2 = sys.argv[3] if len(sys.argv) > 3 else "HOT LAPS"
FONT = r"C:\Windows\Fonts\impact.ttf"
CX, CY = 256, 236   # centre of the burst

# background: magenta, darker at the top
img = Image.new("RGB", (W, H))
px = img.load()
top, bot = (112, 24, 132), (206, 92, 214)
for y in range(H):
    t = y / (H - 1)
    c = tuple(int(a + (b - a) * t) for a, b in zip(top, bot))
    for x in range(W): px[x, y] = c

# rays from the centre, alternating lighter wedges
rays = Image.new("L", (W, H), 0)
d = ImageDraw.Draw(rays)
n = 18
for i in range(n):
    if i % 2: continue
    a0 = 2 * math.pi * i / n + 0.12; a1 = 2 * math.pi * (i + 1) / n + 0.12
    R = 900
    d.polygon([(CX, CY), (CX + R * math.cos(a0), CY + R * math.sin(a0)), (CX + R * math.cos(a1), CY + R * math.sin(a1))], fill=46)
rays = rays.filter(ImageFilter.GaussianBlur(2))
img = Image.composite(Image.new("RGB", (W, H), (255, 230, 255)), img, rays)

# soft glow behind the text
glow = Image.new("L", (W, H), 0)
ImageDraw.Draw(glow).ellipse((CX - 190, CY - 120, CX + 190, CY + 120), fill=120)
glow = glow.filter(ImageFilter.GaussianBlur(60))
img = Image.composite(Image.new("RGB", (W, H), (255, 200, 255)), img, glow)

# stars, each with a faint beam toward the centre
def star(draw, cx, cy, r, fill, rot=0.0):
    pts = []
    for k in range(10):
        rr = r if k % 2 == 0 else r * 0.45
        a = rot - math.pi / 2 + k * math.pi / 5
        pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
    draw.polygon(pts, fill=fill)
stars = [(70, 60, 30, 0.2), (190, 40, 20, -0.3), (330, 52, 26, 0.1), (462, 86, 34, 0.35), (44, 420, 24, -0.2),
         (150, 470, 30, 0.25), (300, 448, 22, -0.1), (440, 430, 38, 0.15), (500, 300, 18, 0.4), (18, 250, 16, 0.0)]
beams = Image.new("L", (W, H), 0)
bd = ImageDraw.Draw(beams)
for sx, sy, r, rot in stars:
    a = math.atan2(CY - sy, CX - sx); p = (-math.sin(a) * r * 0.8, math.cos(a) * r * 0.8)
    bd.polygon([(sx + p[0], sy + p[1]), (sx - p[0], sy - p[1]), (sx + math.cos(a) * 170, sy + math.sin(a) * 170)], fill=60)
beams = beams.filter(ImageFilter.GaussianBlur(6))
img = Image.composite(Image.new("RGB", (W, H), (255, 255, 255)), img, beams)
sd = ImageDraw.Draw(img)
for sx, sy, r, rot in stars: star(sd, sx, sy, r, (255, 255, 255), rot)

# the text: two lines, slanted, yellow with a black outline and a black drop shadow to the lower left
def text_layer(s, size, width):
    f = ImageFont.truetype(FONT, size)
    l, t, r, b = f.getbbox(s)
    while r - l > width and size > 20:
        size -= 2; f = ImageFont.truetype(FONT, size); l, t, r, b = f.getbbox(s)
    lay = Image.new("L", (r - l + 40, b - t + 40), 0)
    ImageDraw.Draw(lay).text((20 - l, 20 - t), s, font=f, fill=255)
    return lay
def slant(lay, k=0.22):
    w, h = lay.size
    return lay.transform((w + int(h * k), h), Image.AFFINE, (1, k, -h * k, 0, 1, 0), resample=Image.BICUBIC)
l1 = slant(text_layer(line1, 150, 452)); l2 = slant(text_layer(line2, 150, 400))
# stretch each line vertically to look like the bold condensed sign lettering
l1 = l1.resize((l1.width, int(l1.height * 1.08)), Image.BICUBIC); l2 = l2.resize((l2.width, int(l2.height * 1.08)), Image.BICUBIC)
gap = -18
total_h = l1.height + l2.height + gap
y1 = CY - total_h // 2; y2 = y1 + l1.height + gap
fill = Image.new("L", (W, H), 0); fill.paste(l1, ((W - l1.width) // 2, y1)); fill.paste(l2, ((W - l2.width) // 2 + 6, y2))
outline = fill.filter(ImageFilter.MaxFilter(7))
shadow = ImageChops.offset(outline, -9, 9).filter(ImageFilter.MaxFilter(3))
img = Image.composite(Image.new("RGB", (W, H), (20, 0, 24)), img, shadow)
img = Image.composite(Image.new("RGB", (W, H), (0, 0, 0)), img, outline)
yellow = Image.new("RGB", (W, H))
yp = yellow.load()
for y in range(H):
    t = min(1, max(0, (y - y1) / max(1, total_h)))
    for x in range(W): yp[x, y] = (255, int(246 - 30 * t), int(10 + 10 * t))
img = Image.composite(yellow, img, fill)

# LED dot grid over everything (each 6x6 cell brighter in the middle)
dots = Image.new("L", (6, 6), 0)
ImageDraw.Draw(dots).ellipse((0.5, 0.5, 4.5, 4.5), fill=255)
dots = dots.filter(ImageFilter.GaussianBlur(0.6))
grid = Image.new("L", (W, H))
for y in range(0, H, 6):
    for x in range(0, W, 6): grid.paste(dots, (x, y))
dark = Image.eval(img, lambda v: int(v * 0.80))
img = Image.composite(img, dark, grid)

img.save(out)
print("wrote", out)
