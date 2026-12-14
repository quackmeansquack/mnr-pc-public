"""Encode a 512x512 PNG as DXT1 (BC1) with mipmaps 512..2 (9 levels, 0x2AAB0 bytes), the layout of the ModSpot sign
textures (AI_COI_*_D in THEME99TEXTUREPACK.PERM.BIN: format 8, top level first, no padding).
dxt1_encode.py <in.png> <out.dxt1> [--check <pack> <hex data offset>]   (--check: confirm the layout on the game's own
texture: each stored level should look like the level above it, halved)"""
import sys, struct
import numpy as np
from PIL import Image

LEVELS = [512 >> i for i in range(9)]   # 512 .. 2

def c565(rgb):   # float rgb (n,3) 0..255 -> uint16
    r = np.clip(np.round(rgb[:, 0] * 31 / 255), 0, 31).astype(np.uint32)
    g = np.clip(np.round(rgb[:, 1] * 63 / 255), 0, 63).astype(np.uint32)
    b = np.clip(np.round(rgb[:, 2] * 31 / 255), 0, 31).astype(np.uint32)
    return (r << 11) | (g << 5) | b
def rgb565(v):
    v = v.astype(np.uint32)
    return np.stack([(v >> 11) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31], -1)

def encode_level(img):   # img: (h, w, 3) uint8, h and w >= 2; returns DXT1 bytes
    h, w, _ = img.shape
    ph, pw = max(4, h), max(4, w)
    if (ph, pw) != (h, w):   # 2x2: repeat into a 4x4 block
        img = np.tile(img, (ph // h, pw // w, 1))
    blocks = img.reshape(ph // 4, 4, pw // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3).astype(np.float64)
    out = bytearray()
    for px in blocks:
        mean = px.mean(0); d = px - mean
        cov = d.T @ d
        if np.allclose(cov, 0):
            axis = np.array([1.0, 1.0, 1.0]) / np.sqrt(3)
        else:
            vals, vecs = np.linalg.eigh(cov); axis = vecs[:, -1]
        t = d @ axis
        e0, e1 = mean + axis * t.max(), mean + axis * t.min()
        best = None
        for _ in range(3):   # refine the end points by least squares on the chosen indices
            c0, c1 = int(c565(e0[None])[0]), int(c565(e1[None])[0])
            if c0 < c1: c0, c1 = c1, c0
            if c0 == c1:
                idx = np.zeros(16, np.uint32); pal = rgb565(np.array([c0, c1, c0, c1]))
            else:
                a, b = rgb565(np.array([c0]))[0], rgb565(np.array([c1]))[0]
                pal = np.stack([a, b, (2 * a + b) / 3, (a + 2 * b) / 3])
                idx = np.argmin(((px[:, None, :] - pal[None]) ** 2).sum(-1), 1).astype(np.uint32)
            err = ((px - pal[idx]) ** 2).sum()
            if best is None or err < best[0]: best = (err, c0, c1, idx)
            if c0 == c1: break
            wt = np.array([1, 0, 2 / 3, 1 / 3])[idx]   # weight of end point 0 per pixel
            A = np.stack([wt, 1 - wt], 1)
            sol, *_ = np.linalg.lstsq(A, px, rcond=None)
            e0, e1 = np.clip(sol[0], 0, 255), np.clip(sol[1], 0, 255)
        _, c0, c1, idx = best
        bits = 0
        for i in range(16): bits |= int(idx[i]) << (2 * i)
        out += struct.pack("<HHI", c0, c1, bits)
    return bytes(out)

def decode_level(data, w, h):
    bw, bh = max(1, w // 4), max(1, h // 4)
    img = np.zeros((bh * 4, bw * 4, 3))
    o = 0
    for by in range(bh):
        for bx in range(bw):
            c0, c1, bits = struct.unpack("<HHI", data[o:o + 8]); o += 8
            a, b = rgb565(np.array([c0]))[0], rgb565(np.array([c1]))[0]
            pal = [a, b, (2 * a + b) / 3, (a + 2 * b) / 3] if c0 > c1 else [a, b, (a + b) / 2, np.zeros(3)]
            for i in range(16): img[by * 4 + i // 4, bx * 4 + i % 4] = pal[(bits >> (2 * i)) & 3]
    return img[:h, :w]

def level_sizes(): return [max(1, s // 4) ** 2 * 8 for s in LEVELS]

if "--check" in sys.argv:
    k = sys.argv.index("--check")
    pack, off = sys.argv[k + 1], int(sys.argv[k + 2], 16)
    D = r"C:\Users\Quack\Games\MNR\extracted\PS3_GAME\USRDIR\DATA\\"
    with open(D + pack, "rb") as f: f.seek(off); data = f.read(sum(level_sizes()))
    o = 0; prev = None
    for s, n in zip(LEVELS, level_sizes()):
        img = decode_level(data[o:o + n], s, s); o += n
        if prev is not None and s >= 8:
            half = prev.reshape(s, 2, s, 2, 3).mean((1, 3))
            print(f"level {s}x{s}: mean difference from the level above, halved = {np.abs(half - img).mean():.1f} (of 255)")
        prev = img
    print("total", hex(o))
    sys.exit(0)

src = Image.open(sys.argv[1]).convert("RGB")
assert src.size == (512, 512)
out = bytearray()
for s in LEVELS:
    lvl = src if s == 512 else src.resize((s, s), Image.LANCZOS)
    out += encode_level(np.asarray(lvl))
assert len(out) == 0x2AAB0, hex(len(out))
open(sys.argv[2], "wb").write(out)
# a decoded preview of the top level, to see the compression
prev = decode_level(out[:131072], 512, 512)
Image.fromarray(np.clip(prev, 0, 255).astype(np.uint8)).save(sys.argv[2] + ".preview.png")
print("wrote", sys.argv[2], hex(len(out)))
