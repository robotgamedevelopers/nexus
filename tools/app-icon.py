# tools/app-icon.py: the app icon's derived files, made from its master, docs/icon/nexus.svg (docs/icon/README.md).
# Run from the checkout's root after the master changes: python3 tools/app-icon.py
# Plain Python and rsvg-convert (librsvg), on the machine that runs it only: nothing in the build runs it, and the files
# it writes are committed.
#   docs/icon/ios/AppIcon<size>@<n>x.png       iOS and iPadOS's loose icons (cmake/ios_info.plist.in, CFBundleIconFiles)
#   docs/icon/apple/Assets.xcassets            the single 1024 px AppIcon that actool compiles into Assets.car for iOS,
#                                              iPadOS and watchOS (cmake/ios.cmake, cmake/watchos.cmake)
#   src/android/res/mipmap-<density>/          the launcher's icons: ic_launcher (the square, rounded), ic_launcher_round
#                                              (a circle) and ic_launcher_foreground (the adaptive icon's front layer)
#   src/android/res/values/ic_launcher_background.xml  the adaptive icon's back layer: the master's own background
# Every Apple PNG is 8-bit RGB with no alpha (the App Store refuses an icon with one): the master's full-bleed background
# makes every pixel opaque, which rsvg-convert writes as RGB; this checks it.
# The adaptive foreground is the master without its background, the 1024 square scaled to the centre 72 dp of the
# layer's 108 dp, as the launcher's mask shows it; the N's corners are then 28 dp from the centre, inside the 33 dp
# circle that every mask keeps.
import json, os, re, struct, subprocess, sys

ROOT = os.getcwd()
MASTER = os.path.join(ROOT, "docs/icon/nexus.svg")
svg = open(MASTER).read()
head = re.match(r"\s*(<svg\b[^>]*>)", svg)
assert head, "the master's root element"
body = svg[head.end():svg.rindex("</svg>")]
bg_rect = re.search(r'<rect width="1024" height="1024" fill="(#[0-9A-Fa-f]{6})"\s*/>', body)
assert bg_rect, "the master's full-bleed background"
background = bg_rect.group(1).upper()
art = body[:bg_rect.start()] + body[bg_rect.end():]


def doc(view, inner, defs=""):
    lo, size = view
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{lo} {lo} {size} {size}">'
            f"<defs>{defs}</defs>{inner}</svg>")


def render(text, px, out):
    os.makedirs(os.path.dirname(out), exist_ok=True)
    subprocess.run(["rsvg-convert", "-w", str(px), "-h", str(px), "-o", out], input=text.encode(), check=True)


def colour_type(path):
    d = open(path, "rb").read(26)
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    w, h, depth, ctype = struct.unpack(">IIBB", d[16:26])
    return w, h, depth, ctype


def apple(px, out):
    render(svg, px, out)
    w, h, depth, ctype = colour_type(out)
    assert (w, h, depth, ctype) == (px, px, 8, 2), f"{out}: {w}x{h} depth {depth} colour type {ctype}, not 8-bit RGB"


# iOS and iPadOS's loose icons, the names cmake/ios_info.plist.in lists.
for points, scales in ((20, (2, 3)), (29, (2, 3)), (40, (2, 3)), (60, (2, 3)), (76, (2,)), (83.5, (2,))):
    for n in scales:
        name = f"{points:g}x{points:g}@{n}x"
        apple(round(points * n), f"{ROOT}/docs/icon/ios/AppIcon{name}.png")

# The asset catalog: one 1024 px image, universal for iOS and for watchOS.
catalog = f"{ROOT}/docs/icon/apple/Assets.xcassets"
apple(1024, f"{catalog}/AppIcon.appiconset/AppIcon1024x1024.png")
info = {"author": "xcode", "version": 1}
with open(f"{catalog}/Contents.json", "w") as f:
    json.dump({"info": info}, f, indent=2)
    f.write("\n")
with open(f"{catalog}/AppIcon.appiconset/Contents.json", "w") as f:
    json.dump({"images": [{"filename": "AppIcon1024x1024.png", "idiom": "universal", "platform": p, "size": "1024x1024"}
                          for p in ("ios", "watchos")], "info": info}, f, indent=2)
    f.write("\n")

# Android. The legacy icons fill 44 of their 48 dp: a square rounded at 8 dp, and a circle.
res = f"{ROOT}/src/android/res"
margin = 1024 * 2 / 44
legacy_view = (-margin, 1024 + 2 * margin)
square = '<clipPath id="launcher-mask"><rect width="1024" height="1024" rx="186.18"/></clipPath>'
circle = '<clipPath id="launcher-mask"><circle cx="512" cy="512" r="512"/></clipPath>'
masked = f'<g clip-path="url(#launcher-mask)">{body}</g>'
# The adaptive layer is 108 dp, the master's 1024 square its centre 72 dp: 1536 units, 256 on each side.
fore_view = (-256, 1536)
for density, scale in (("mdpi", 1), ("hdpi", 1.5), ("xhdpi", 2), ("xxhdpi", 3), ("xxxhdpi", 4)):
    render(doc(legacy_view, masked, square), round(48 * scale), f"{res}/mipmap-{density}/ic_launcher.png")
    render(doc(legacy_view, masked, circle), round(48 * scale), f"{res}/mipmap-{density}/ic_launcher_round.png")
    render(doc(fore_view, art), round(108 * scale), f"{res}/mipmap-{density}/ic_launcher_foreground.png")
os.makedirs(f"{res}/values", exist_ok=True)
with open(f"{res}/values/ic_launcher_background.xml", "w") as f:
    f.write('<?xml version="1.0" encoding="utf-8"?>\n'
            "<!-- The adaptive icon's back layer (mipmap-anydpi-v26): the background of docs/icon/nexus.svg, written by\n"
            "     tools/app-icon.py. -->\n"
            "<resources>\n"
            f'    <color name="ic_launcher_background">{background}</color>\n'
            "</resources>\n")
print("background", background)
