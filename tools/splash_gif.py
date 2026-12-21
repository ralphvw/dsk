#!/usr/bin/env python3
"""Record dsk's opening animation in a pty and render it to an animated GIF.

Needs pillow and pyte, e.g.:

    uv run --with pillow --with pyte tools/splash_gif.py docs/splash.gif

JetBrains Mono is used when fontconfig or the common install paths find it (or
pass --font and --bold-font). Braille cells are drawn as dots directly, so any
monospace font works as a fallback. The binary defaults to build-release/dsk;
pass --binary to use another.
"""

import argparse
import codecs
import fcntl
import os
import pty
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path

import pyte
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent

BG = (12, 13, 16)
FG = (0xF5, 0xF5, 0xF7)
# Theme colours pinned in the GIF palette so thin text stays crisp and on-theme.
THEME = [
    (0xF5, 0xF5, 0xF7),  # text
    (0x0A, 0x84, 0xFF),  # accent
    (0x64, 0xD2, 0xFF),  # accent hi
    (0x8E, 0x8E, 0x93),  # secondary
    (0x63, 0x63, 0x66),  # tertiary
    (0x3A, 0x3A, 0x3C),  # hairline
    (0x1C, 0x1C, 0x1E),  # faint
    BG,
    (255, 255, 255),
    (0, 0, 0),
]


def capture(binary, cols, rows, duration):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    home = tempfile.mkdtemp(prefix="dsk-splash-")
    env = dict(os.environ)
    env.update(
        {
            "TERM": "xterm-256color",
            "COLORTERM": "truecolor",
            "DEEPSEEK_API_KEY": "sk-splash",
            "DSK_HOME": home,
            "DEEPSEEK_BASE_URL": "http://127.0.0.1:9",
        }
    )
    env.pop("DSK_REDUCE_MOTION", None)
    pid = os.fork()
    if pid == 0:
        os.setsid()
        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
        os.dup2(slave, 0)
        os.dup2(slave, 1)
        os.dup2(slave, 2)
        os.close(master)
        os.close(slave)
        os.execvpe(str(binary), ["dsk"], env)
    os.close(slave)

    screen = pyte.Screen(cols, rows)
    stream = pyte.Stream(screen)
    decoder = codecs.getincrementaldecoder("utf-8")("replace")
    fps = 20
    frames = []
    try:
        t0 = time.monotonic()
        step = 1.0 / fps
        next_frame = t0
        while time.monotonic() - t0 < duration:
            now = time.monotonic()
            ready, _, _ = select.select([master], [], [], max(0.0, min(next_frame - now, 0.005)))
            if ready:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    break
                if not data:
                    break
                stream.feed(decoder.decode(data))
            now = time.monotonic()
            if now >= next_frame:
                frames.append(snapshot(screen))
                next_frame += step
                if next_frame < now:
                    next_frame = now + step
    finally:
        try:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
        except OSError:
            pass
        os.close(master)
        shutil.rmtree(home, ignore_errors=True)
    while frames and all(not cell[0].strip() for row in frames[0] for cell in row):
        frames.pop(0)
    return frames, fps


def snapshot(screen):
    return [
        [(row[x].data, row[x].fg, row[x].bg, row[x].bold) for x in range(screen.columns)]
        for row in (screen.buffer[y] for y in range(screen.lines))
    ]


def parse_color(name, default):
    if name == "default":
        return default
    if name.startswith("#"):
        name = name[1:]
    if len(name) == 6 and all(c in "0123456789abcdefABCDEF" for c in name):
        return tuple(int(name[i : i + 2], 16) for i in (0, 2, 4))
    named = {
        "black": (0, 0, 0),
        "red": (205, 49, 49),
        "green": (13, 188, 121),
        "brown": (229, 229, 16),
        "blue": (36, 114, 200),
        "magenta": (188, 63, 188),
        "cyan": (17, 168, 205),
        "white": (229, 229, 229),
        "brightblack": (102, 102, 102),
        "brightred": (241, 76, 76),
        "brightgreen": (35, 209, 139),
        "brightbrown": (245, 245, 67),
        "brightblue": (59, 142, 234),
        "brightmagenta": (214, 112, 214),
        "brightcyan": (41, 184, 219),
        "brightwhite": (255, 255, 255),
    }
    return named.get(name, default)


def fc_match(pattern):
    try:
        out = subprocess.run(
            ["fc-match", "-f", "%{file}", pattern], capture_output=True, text=True, check=True
        ).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return None
    return out if out and os.path.isfile(out) else None


def jetbrains_paths():
    paths = []
    for path, family in fc_fonts():
        fam = family.lower()
        name = os.path.basename(path).lower()
        if "jetbrains" in fam and "mono" in fam and "italic" not in name and "oblique" not in name:
            paths.append(path)
    for candidate in (
        Path.home() / "Library/Fonts/JetBrainsMonoNerdFont-Regular.ttf",
        Path.home() / "Library/Fonts/JetBrainsMono-Regular.ttf",
        Path("/Library/Fonts/JetBrainsMono-Regular.ttf"),
        Path("/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf"),
        Path("/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf"),
        Path.home() / ".local/share/fonts/JetBrainsMono-Regular.ttf",
    ):
        if candidate.is_file():
            paths.append(str(candidate))
    return paths


def fc_fonts():
    try:
        out = subprocess.run(
            ["fc-list", "-f", "%{file}\t%{family}\n"], capture_output=True, text=True, check=True
        ).stdout
    except (OSError, subprocess.CalledProcessError):
        return []
    fonts = []
    for line in out.splitlines():
        path, _, family = line.partition("\t")
        if path and os.path.isfile(path):
            fonts.append((path, family))
    return fonts


def bold_variant(regular):
    path = Path(regular)
    for name in (path.name.replace("Regular", "Bold"), path.name.replace("regular", "bold")):
        candidate = path.with_name(name)
        if candidate.is_file():
            return str(candidate)
    return regular


def pick_fonts(regular_arg, bold_arg):
    if regular_arg:
        if not os.path.isfile(regular_arg):
            sys.exit(f"splash_gif.py: font not found: {regular_arg}")
        return regular_arg, bold_arg or bold_variant(regular_arg)
    candidates = jetbrains_paths()
    regular = next((p for p in candidates if "regular" in os.path.basename(p).lower()), None)
    if regular:
        bold = bold_arg or next(
            (p for p in candidates if "bold" in os.path.basename(p).lower()), bold_variant(regular)
        )
        return regular, bold
    regular = fc_match("monospace") or fc_match(":charset=28ff")
    if not regular:
        sys.exit("splash_gif.py: no monospace font found (try --font)")
    return regular, fc_match("monospace:weight=bold") or regular


BRAILLE_DOTS = ((0x01, 0x08), (0x02, 0x10), (0x04, 0x20), (0x40, 0x80))


def braille_bits(ch):
    if len(ch) == 1 and 0x2800 <= ord(ch) <= 0x28FF:
        return ord(ch) - 0x2800
    return None


def draw_braille(draw, x0, y0, cw, ch, bits, color):
    if not bits:
        return
    radius = min(cw * 0.16, ch * 0.085)
    xs = (x0 + cw * 0.25, x0 + cw * 0.75)
    ys = [y0 + ch * (0.14 + 0.24 * row) for row in range(4)]
    for row in range(4):
        for col in range(2):
            if bits & BRAILLE_DOTS[row][col]:
                cx, cy = xs[col], ys[row]
                draw.ellipse((cx - radius, cy - radius, cx + radius, cy + radius), fill=color)


def render(frames, cols, rows, font_size, regular_arg, bold_arg):
    regular, bold = pick_fonts(regular_arg, bold_arg)
    scale = 2  # draw large, then downsample for smooth dots and edges
    font = ImageFont.truetype(regular, font_size * scale)
    bold_font = ImageFont.truetype(bold, font_size * scale)
    cell_w = int(round(font.getlength("M")))
    ascent, descent = font.getmetrics()
    cell_h = ascent + descent
    width = cell_w * cols // scale
    height = cell_h * rows // scale
    images = []
    for frame in frames:
        img = Image.new("RGB", (width * scale, height * scale), BG)
        draw = ImageDraw.Draw(img)
        for y, row in enumerate(frame):
            for x, (ch, fg, bg, is_bold) in enumerate(row):
                bgc = parse_color(bg, BG)
                if bgc != BG:
                    draw.rectangle(
                        [x * cell_w, y * cell_h, (x + 1) * cell_w - 1, (y + 1) * cell_h - 1],
                        fill=bgc,
                    )
                if ch and ch != " ":
                    color = parse_color(fg, FG)
                    bits = braille_bits(ch)
                    if bits is not None:
                        draw_braille(draw, x * cell_w, y * cell_h, cell_w, cell_h, bits, color)
                    else:
                        draw.text(
                            (x * cell_w, y * cell_h),
                            ch,
                            font=bold_font if is_bold else font,
                            fill=color,
                        )
        images.append(img.resize((width, height), Image.LANCZOS))
    return images


def build_palette(images, width, height):
    sample = [images[i] for i in range(2, len(images), max(1, len(images) // 8))][:8]
    count = 4
    rows = (len(sample) + count - 1) // count
    sheet = Image.new("RGB", (width * count, height * rows), BG)
    for i, im in enumerate(sample):
        sheet.paste(im, ((i % count) * width, (i // count) * height))
    palette = sheet.quantize(colors=120, method=Image.Quantize.MEDIANCUT)
    colors = palette.getpalette()
    existing = {tuple(colors[i : i + 3]) for i in range(0, len(colors), 3)}
    for c in THEME:
        if c not in existing:
            colors.extend(c)
    palette = Image.new("P", (1, 1))
    palette.putpalette(colors)
    return palette


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", nargs="?", default=str(ROOT / "docs/splash.gif"))
    parser.add_argument("--binary", default=str(ROOT / "build-release/dsk"))
    parser.add_argument("--cols", type=int, default=90)
    parser.add_argument("--rows", type=int, default=26)
    parser.add_argument("--duration", type=float, default=3.8)
    parser.add_argument("--font-size", type=int, default=18)
    parser.add_argument("--font", default=None, help="regular monospace font file")
    parser.add_argument("--bold-font", default=None, help="bold monospace font file")
    args = parser.parse_args()
    if not os.path.isfile(args.binary):
        sys.exit(f"splash_gif.py: {args.binary} not found; build it first (./install.sh)")

    frames, fps = capture(args.binary, args.cols, args.rows, args.duration)
    images = render(frames, args.cols, args.rows, args.font_size, args.font, args.bold_font)
    width, height = images[0].size
    palette = build_palette(images, width, height)
    quantized = [im.quantize(palette=palette, dither=Image.Dither.NONE) for im in images]
    quantized[0].save(
        args.output,
        save_all=True,
        append_images=quantized[1:],
        duration=int(1000 / fps),
        loop=0,
        optimize=True,
        disposal=1,
    )
    print(f"wrote {args.output} ({width}x{height}, {len(frames)} frames)")


if __name__ == "__main__":
    main()
