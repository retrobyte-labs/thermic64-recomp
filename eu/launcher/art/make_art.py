#!/usr/bin/env python3
"""Draws the Thermic64 artwork (app icon, cover, hero, logo, banner) as SVG and PNG.

All shapes are original: rising warm air ("thermals"), a generic delta-wing hang
glider and a hill. Text is converted to outlines, so the SVG files do not need
any font. Needs fontTools (for the outlines), rsvg-convert and ImageMagick
(`convert`, for the .ico).

    python3 eu/launcher/art/make_art.py [--font /path/to/Bold.ttf]

Writes next to this script. The generated files are committed; run this only
to change the artwork.
"""
import argparse
import math
import shutil
import subprocess
import sys
from pathlib import Path

from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = Path(__file__).resolve().parent

NAVY, BLUE, AMBER = "#0D1F45", "#1F5C94", "#F4A640"
HILL, HILL2 = "#0A2A3C", "#103B52"
CREAM, VERMILION, KEEL = "#FBF6E9", "#E8542B", "#9B2D14"
WARM, WHITE, ACCENT = "#FFE9B0", "#FFFFFF", "#FFB84D"


# ---------------------------------------------------------------- text outlines
class Font:
    def __init__(self, path):
        self.f = TTFont(path)
        self.gs = self.f.getGlyphSet()
        self.cmap = self.f.getBestCmap()
        self.upm = self.f["head"].unitsPerEm
        self.hmtx = self.f["hmtx"]

    def width(self, text, size, tracking=0.0):
        w = 0.0
        for ch in text:
            w += self.hmtx[self.cmap[ord(ch)]][0] * size / self.upm + tracking * size
        return w - tracking * size

    def path(self, text, size, x, y, tracking=0.0, anchor="start"):
        """SVG path data for text with its baseline at y."""
        total = self.width(text, size, tracking)
        if anchor == "middle":
            x -= total / 2
        elif anchor == "end":
            x -= total
        s = size / self.upm
        out = []
        for ch in text:
            name = self.cmap[ord(ch)]
            pen = SVGPathPen(self.gs)
            tp = TransformPen(pen, (s, 0, 0, -s, x, y))
            self.gs[name].draw(tp)
            out.append(pen.getCommands())
            x += self.hmtx[name][0] * s + tracking * size
        return " ".join(c for c in out if c)


# ----------------------------------------------------------------- scene parts
def sky(w, h, uid="sky"):
    return (f'<defs><linearGradient id="{uid}" x1="0" y1="0" x2="0" y2="1">'
            f'<stop offset="0" stop-color="{NAVY}"/><stop offset="0.55" stop-color="{BLUE}"/>'
            f'<stop offset="1" stop-color="{AMBER}"/></linearGradient></defs>'
            f'<rect width="{w}" height="{h}" fill="url(#{uid})"/>')


def sun(cx, cy, r):
    return f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="#FFD98A"/>'


def hills(w, h, base, kind="icon"):
    """Two dark hill silhouettes along the bottom edge."""
    b = base
    if kind == "wide":
        back = (f"M0 {b-60} C{w*.15} {b-110} {w*.3} {b-40} {w*.45} {b-70} "
                f"S{w*.75} {b-130} {w} {b-50} L{w} {h} L0 {h} Z")
        front = (f"M0 {b} C{w*.2} {b-40} {w*.35} {b+10} {w*.55} {b-20} "
                 f"S{w*.85} {b-60} {w} {b-10} L{w} {h} L0 {h} Z")
    else:
        back = (f"M0 {b-30} C{w*.25} {b-80} {w*.5} {b-10} {w*.7} {b-45} "
                f"S{w*.92} {b-70} {w} {b-35} L{w} {h} L0 {h} Z")
        front = (f"M0 {b+10} C{w*.3} {b-25} {w*.55} {b+25} {w*.8} {b-5} "
                 f"S{w*.95} {b-15} {w} {b} L{w} {h} L0 {h} Z")
    return f'<path d="{back}" fill="{HILL2}"/><path d="{front}" fill="{HILL}"/>'


def _smooth(points):
    """Catmull-Rom through points, as a cubic Bezier path."""
    d = f"M{points[0][0]:.1f} {points[0][1]:.1f}"
    for i in range(len(points) - 1):
        p0 = points[max(i - 1, 0)]
        p1, p2 = points[i], points[i + 1]
        p3 = points[min(i + 2, len(points) - 1)]
        c1 = (p1[0] + (p2[0] - p0[0]) / 6, p1[1] + (p2[1] - p0[1]) / 6)
        c2 = (p2[0] - (p3[0] - p1[0]) / 6, p2[1] - (p3[1] - p1[1]) / 6)
        d += f" C{c1[0]:.1f} {c1[1]:.1f} {c2[0]:.1f} {c2[1]:.1f} {p2[0]:.1f} {p2[1]:.1f}"
    return d


def ribbons(specs, uid="rb"):
    """Rising warm-air ribbons. spec = (x, y_bottom, y_top, amplitude, phase, width)."""
    defs, body = [], []
    for i, (x, yb, yt, amp, ph, sw) in enumerate(specs):
        gid = f"{uid}{i}"
        defs.append(f'<linearGradient id="{gid}" gradientUnits="userSpaceOnUse" x1="0" y1="{yb}" x2="0" y2="{yt}">'
                    f'<stop offset="0" stop-color="{WARM}" stop-opacity="0.95"/>'
                    f'<stop offset="1" stop-color="{WARM}" stop-opacity="0"/></linearGradient>')
        n = 9
        pts = []
        for k in range(n):
            t = k / (n - 1)
            pts.append((x + amp * math.sin(ph + t * 2 * math.pi * 1.25) * (0.55 + 0.45 * t),
                        yb + (yt - yb) * t))
        body.append(f'<path d="{_smooth(pts)}" fill="none" stroke="url(#{gid})" '
                    f'stroke-width="{sw}" stroke-linecap="round"/>')
    return "<defs>" + "".join(defs) + "</defs>" + "".join(body)


def glider(cx, cy, scale, rot=-8):
    """Generic delta-wing hang glider seen from below, with the pilot hanging in the keel."""
    return (f'<g transform="translate({cx} {cy}) rotate({rot}) scale({scale})">'
            f'<polygon points="0,-36 -135,24 0,8" fill="{VERMILION}"/>'
            f'<polygon points="0,-36 135,24 0,8" fill="{KEEL}"/>'
            f'<polygon points="0,-36 -135,24 -122,24 0,-26" fill="{CREAM}"/>'
            f'<polygon points="0,-36 135,24 122,24 0,-26" fill="{CREAM}" fill-opacity="0.8"/>'
            f'<path d="M-34 14 L0 50 L34 14" fill="none" stroke="{NAVY}" stroke-width="5" '
            f'stroke-linecap="round" stroke-linejoin="round"/>'
            f'<rect x="-8" y="42" width="16" height="44" rx="8" fill="{NAVY}"/>'
            f'<circle cx="0" cy="36" r="9" fill="{NAVY}"/>'
            f'</g>')


def svg(w, h, body):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">'
            f'{body}</svg>\n')


# ---------------------------------------------------------------------- assets
def icon_scene(s=512):
    k = s / 512
    return (sky(s, s) + sun(120 * k, 118 * k, 44 * k)
            + ribbons([(150 * k, 470 * k, 130 * k, 34 * k, 0.0, 30 * k),
                       (250 * k, 480 * k, 90 * k, 40 * k, 1.9, 36 * k),
                       (352 * k, 470 * k, 150 * k, 30 * k, 3.6, 28 * k)])
            + hills(s, s, 470 * k) + glider(342 * k, 200 * k, 1.3 * k))


def mark_scene(s=512):
    k = s / 512
    return (ribbons([(150 * k, 470 * k, 130 * k, 34 * k, 0.0, 30 * k),
                     (250 * k, 480 * k, 90 * k, 40 * k, 1.9, 36 * k),
                     (352 * k, 470 * k, 150 * k, 30 * k, 3.6, 28 * k)], uid="mk")
            + glider(342 * k, 200 * k, 1.3 * k))


def cover(font):
    w, h = 600, 900
    size, tr = 84, 0.03
    total = font.width("THERMIC64", size, tr)
    x0 = w / 2 - total / 2
    title = font.path("THERMIC", size, x0, 770, tr)
    n64 = font.path("64", size, x0 + font.width("THERMIC", size, tr) + tr * size, 770, tr)
    sub = font.path("RECOMPILED", 38, w / 2, 830, 0.34, "middle")
    return (sky(w, h) + sun(480, 150, 52)
            + ribbons([(150, 700, 250, 40, 0.0, 34), (300, 720, 150, 48, 1.9, 40), (450, 700, 300, 34, 3.6, 30)])
            + glider(285, 270, 1.45) + hills(w, h, 700)
            + f'<path d="{title}" fill="{WHITE}"/><path d="{n64}" fill="{ACCENT}"/>'
            + f'<path d="{sub}" fill="{WARM}"/>')


def hero():
    w, h = 1920, 620
    return (sky(w, h) + sun(1040, 140, 74)
            + ribbons([(1250, 560, 60, 70, 0.0, 44), (1420, 580, 20, 82, 1.9, 52), (1600, 560, 90, 66, 3.6, 40),
                       (1780, 580, 40, 74, 5.0, 46)], uid="hr")
            + glider(1470, 215, 2.2) + glider(1790, 105, 0.85, rot=-5)
            + hills(w, h, 560, "wide"))


def logo(font):
    size = 158
    word = font.path("Thermic", size, 440, 252, 0.0, "start")
    n64 = font.path("64", size, 440 + font.width("Thermic", size) + 4, 252, 0.0, "start")
    sub = font.path("RECOMPILED", 52, 446, 336, 0.42, "start")
    return (f'<g transform="translate(20 30)">'
            f'<g transform="scale({360/512})"><clipPath id="lc"><rect width="512" height="512" rx="92"/></clipPath>'
            f'<g clip-path="url(#lc)">{icon_scene(512)}</g></g></g>'
            f'<path d="{word}" fill="{WHITE}"/><path d="{n64}" fill="{ACCENT}"/>'
            f'<path d="{sub}" fill="{WARM}"/>')


def banner(font):
    w, h = 1280, 640
    size = 124
    word = font.path("Thermic", size, 84, 372, 0.0, "start")
    n64 = font.path("64", size, 84 + font.width("Thermic", size) + 4, 372, 0.0, "start")
    sub = font.path("RECOMPILED", 40, 90, 438, 0.42, "start")
    return (sky(w, h) + sun(1160, 120, 52)
            + ribbons([(930, 590, 80, 52, 0.0, 34), (1050, 600, 40, 60, 1.9, 40), (1170, 590, 110, 48, 3.6, 32),
                       (1250, 600, 60, 40, 5.0, 28)], uid="bn")
            + glider(1050, 250, 1.45) + hills(w, h, 580, "wide")
            + f'<path d="{word}" fill="{WHITE}"/><path d="{n64}" fill="{ACCENT}"/>'
            + f'<path d="{sub}" fill="{WARM}"/>')


def render(svg_file, png_file, w=None):
    cmd = ["rsvg-convert", str(svg_file), "-o", str(png_file)]
    if w:
        cmd[1:1] = ["-w", str(w)]
    subprocess.run(cmd, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", default="/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf")
    args = ap.parse_args()
    font = Font(args.font)
    for tool in ("rsvg-convert", "convert"):
        if not shutil.which(tool):
            sys.exit(f"{tool} not found")

    files = {
        "icon": (512, 512, icon_scene(512)),
        "icon-mark": (512, 512, mark_scene(512)),
        "cover": (600, 900, cover(font)),
        "hero": (1920, 620, hero()),
        "logo": (1400, 420, logo(font)),
        "banner": (1280, 640, banner(font)),
    }
    for name, (w, h, body) in files.items():
        (HERE / f"{name}.svg").write_text(svg(w, h, body))
        render(HERE / f"{name}.svg", HERE / f"{name}.png")
    render(HERE / "cover.svg", HERE / "cover@2x.png", 1200)
    # Windows icon: sizes 16 to 256, PNG inside
    tmp = []
    for s in (16, 24, 32, 48, 64, 128, 256):
        p = HERE / f".ico{s}.png"
        render(HERE / "icon.svg", p, s)
        tmp.append(str(p))
    subprocess.run(["convert", *tmp, str(HERE / "Thermic64.ico")], check=True)
    for p in tmp:
        Path(p).unlink()
    print("ok:", ", ".join(sorted(p.name for p in HERE.iterdir() if p.suffix in (".svg", ".png", ".ico"))))


if __name__ == "__main__":
    main()
