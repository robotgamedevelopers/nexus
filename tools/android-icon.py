# tools/android-icon.py IN.png RESDIR: the Android launcher's icon (RESDIR is src/android/res), from nexus's iOS icon
# (docs/icon/ios/AppIcon1024x1024.png: 8-bit RGB, a rounded square on white). Plain Python, no imaging library:
#   mipmap-<density>/ic_launcher.png             the rounded square, its white corners transparent, at 48, 72, 96, 144
#                                                and 192 px (mdpi to xxxhdpi)
#   mipmap-<density>/ic_launcher_round.png       the same clipped to a circle
#   mipmap-<density>/ic_launcher_foreground.png  the adaptive icon's 108 dp (108 to 432 px), opaque: the rounded square
#                                                with its corners filled black, filling the centre 72 dp that every
#                                                launcher's mask shows, on black; mipmap-anydpi-v26 sets it on black
# Each is resized by area averaging over premultiplied alpha.
import os, struct, sys, zlib

src, out = sys.argv[1], sys.argv[2]
data = open(src, "rb").read()
assert data[:8] == b"\x89PNG\r\n\x1a\n"
pos, idat, w, h = 8, b"", 0, 0
while pos < len(data):
    n, kind = struct.unpack(">I4s", data[pos:pos + 8])
    body = data[pos + 8:pos + 8 + n]
    if kind == b"IHDR":
        w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
        assert depth == 8 and ctype == 2 and inter == 0
    elif kind == b"IDAT":
        idat += body
    pos += 12 + n
raw = zlib.decompress(idat)
bpp, stride = 3, w * 3
px = bytearray(h * stride)
prev = bytearray(stride)
i = 0
for y in range(h):
    f = raw[i]; i += 1
    line = bytearray(raw[i:i + stride]); i += stride
    for x in range(stride):
        a = line[x - bpp] if x >= bpp else 0
        b = prev[x]
        c = prev[x - bpp] if x >= bpp else 0
        if f == 1: line[x] = (line[x] + a) & 255
        elif f == 2: line[x] = (line[x] + b) & 255
        elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
        elif f == 4:
            p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
    px[y * stride:(y + 1) * stride] = line
    prev = line

def lum(k):
    return (px[k * 3] + px[k * 3 + 1] + px[k * 3 + 2]) // 3

# The rounded square's bounds and corner radius, found where nothing crosses its edge (row and column 300).
def dark(x, y): return lum(y * w + x) < 60
L = next(x for x in range(w) if dark(x, 300)); R = next(x for x in range(w - 1, -1, -1) if dark(x, 300))
T = next(y for y in range(h) if dark(300, y)); B = next(y for y in range(h - 1, -1, -1) if dark(300, y))
first = next(x for x in range(w) if dark(x, T + 1))
rad = first - L
print("square", L, R, T, B, "radius", rad)
# Coverage of each pixel by the rounded square, anti-aliased over one pixel.
def cover(x, y):
    l, r, t, b = L - 0.5, R + 0.5, T - 0.5, B + 0.5
    qx = min(max(x, l + rad), r - rad); qy = min(max(y, t + rad), b - rad)
    d = ((x - qx) ** 2 + (y - qy) ** 2) ** 0.5
    edge = min(x - l, r - x, y - t, b - y) if (x - qx == 0 and y - qy == 0) else rad - d
    return max(0.0, min(1.0, edge + 0.5))
inside = [cover(k % w, k // w) for k in range(w * h)]

def write(path, rgba, n):
    rows = b"".join(b"\x00" + bytes(rgba[y * n * 4:(y + 1) * n * 4]) for y in range(n))
    def chunk(t, b): return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(png)

def weights(n):
    # For each of n output pixels over w input pixels: the input pixels it covers, and how much of each.
    out, s = [], w / n
    for i in range(n):
        a, b = i * s, (i + 1) * s
        taps = []
        for j in range(int(a), min(w, int(b) + 1)):
            f = min(b, j + 1) - max(a, j)
            if f > 1e-9: taps.append((j, f / s))
        out.append(taps)
    return out

def resize(planes, n):
    # planes: premultiplied r, g, b and alpha, each a list of w*h floats; returns n*n RGBA bytes.
    wt = weights(n)
    rgba = bytearray(n * n * 4)
    mids = []
    for p in planes:
        mid = [0.0] * (n * h)
        for y in range(h):
            row = p[y * w:(y + 1) * w]
            for x, taps in enumerate(wt):
                mid[y * n + x] = sum(row[j] * f for j, f in taps)
        mids.append(mid)
    for y, taps in enumerate(wt):
        for x in range(n):
            v = [sum(m[j * n + x] * f for j, f in taps) for m in mids]
            a = v[3]
            for c in range(3):
                rgba[(y * n + x) * 4 + c] = max(0, min(255, round(v[c] * 255 / a))) if a > 0 else 0
            rgba[(y * n + x) * 4 + 3] = max(0, min(255, round(a)))
    return rgba

cx, cy, rr = (w - 1) / 2, (h - 1) / 2, w / 2
masters = {"ic_launcher": [[], [], [], []], "ic_launcher_round": [[], [], [], []], "ic_launcher_foreground": [[], [], [], []]}
for k in range(w * h):
    c = inside[k]
    x, y = k % w, k // w
    rgb = px[k * 3:k * 3 + 3] if c >= 1 else b"\x00\x00\x00"
    a_legacy = 255.0 * c
    a_round = 255.0 * max(0.0, min(1.0, rr - ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5))
    for name, a in (("ic_launcher", a_legacy), ("ic_launcher_round", a_round), ("ic_launcher_foreground", 255.0)):
        m = masters[name]
        for ch in range(3): m[ch].append(rgb[ch] * a / 255.0)
        m[3].append(a)

sizes = {"mdpi": 1, "hdpi": 1.5, "xhdpi": 2, "xxhdpi": 3, "xxxhdpi": 4}
for density, scale in sizes.items():
    for name, base in (("ic_launcher", 48), ("ic_launcher_round", 48), ("ic_launcher_foreground", 108)):
        n = int(base * scale)
        if name == "ic_launcher_foreground":
            # The icon fills the 72 dp the launcher's mask shows, on black out to the 108 dp canvas, so that it reads
            # as the iOS icon does, the n framed by its black.
            m = round(n * 72 / 108)
            inner, rgba, o = resize(masters[name], m), bytearray(b"\x00\x00\x00\xff" * (n * n)), (n - m) // 2
            for y in range(m):
                rgba[((y + o) * n + o) * 4:((y + o) * n + o + m) * 4] = inner[y * m * 4:(y + 1) * m * 4]
        else:
            rgba = resize(masters[name], n)
        write(f"{out}/mipmap-{density}/{name}.png", rgba, n)
        print(density, name, n)
