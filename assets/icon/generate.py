"""Draws the GhostMedia icon and exports every size. Needs Pillow and Edge or Chrome.

    python assets/icon/generate.py <path to msedge.exe or chrome.exe>
"""
import pathlib
import subprocess
import sys
import tempfile

from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
INK = "#101B4F"

DEFS = """<defs>
    <linearGradient id="night" x1="0" y1="0" x2="0.6" y2="1">
      <stop offset="0" stop-color="#2F55D4"/><stop offset="0.55" stop-color="#172E85"/><stop offset="1" stop-color="#0B1444"/>
    </linearGradient>
    <radialGradient id="glow" cx="0.5" cy="0.5" r="0.5">
      <stop offset="0" stop-color="#43E8D0" stop-opacity="0.45"/><stop offset="1" stop-color="#43E8D0" stop-opacity="0"/>
    </radialGradient>
    <linearGradient id="sheet" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#FFFFFF"/><stop offset="0.6" stop-color="#EAF3FF"/><stop offset="1" stop-color="#A9C8F7"/>
    </linearGradient>
    <linearGradient id="phones" gradientUnits="userSpaceOnUse" x1="0" y1="260" x2="0" y2="640">
      <stop offset="0" stop-color="#6BFAE3"/><stop offset="1" stop-color="#17B8A6"/>
    </linearGradient>
  </defs>"""


def ghost(half_width, bottom):
    """A domed head over a hem shaped like a sound wave."""
    left, right = 512 - half_width, 512 + half_width
    lobe = 2 * half_width / 5
    hem = f"C {right} {bottom + 70} {right - lobe + 28:g} {bottom + 70} {right - lobe:g} {bottom} "
    for index in range(1, 4):
        x = right - index * lobe
        dx, dy = (18, -45) if index % 2 else (28, 70)
        hem += f"C {x - dx:g} {bottom + dy} {x - lobe + dx:g} {bottom + dy} {x - lobe:g} {bottom} "
    hem += f"C {left + lobe - 28:g} {bottom + 70} {left} {bottom + 70} {left} {bottom} "
    return f"M {left} {bottom} V 500 A {half_width} {half_width} 0 0 1 {right} 500 V {bottom} {hem}Z"


def headphones(paint, band, cup_x=246, cup_width=84):
    cups = "".join(f'<rect x="{x}" y="472" width="{cup_width}" height="164" rx="38" fill="{paint}"/>'
                   for x in (cup_x, 1024 - cup_x - cup_width))
    return (f'<path d="M 290 520 V 500 A 222 222 0 0 1 734 500 V 520" fill="none" stroke="{paint}" '
            f'stroke-width="{band}" stroke-linecap="round"/>{cups}')


def picture(small):
    parts = ['<circle cx="512" cy="540" r="410" fill="url(#glow)"/>', f'<path d="{ghost(200, 770)}" fill="url(#sheet)"/>']
    if small:
        parts += [f'<ellipse cx="{x}" cy="560" rx="48" ry="68" fill="{INK}"/>' for x in (428, 596)]
    else:
        for x in (434, 590):
            parts.append(f'<ellipse cx="{x}" cy="510" rx="35" ry="49" fill="{INK}"/><circle cx="{x + 12}" cy="489" r="13" fill="#FFF"/>')
        for index, height in enumerate((34, 72, 108, 72, 34)):
            parts.append(f'<rect x="{428 + index * 37}" y="{650 - height // 2}" width="20" height="{height}" rx="10" fill="{INK}"/>')
    parts.append(headphones("url(#phones)", 54 if small else 40))
    return "".join(parts)


def svg(body, box="0 0 1024 1024", defs=DEFS):
    content = "\n  ".join(filter(None, (defs, body)))
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{box}">\n  {content}\n</svg>\n'


def tile(margin, radius, scale, small):
    size = 1024 - 2 * margin
    return svg(f'<rect x="{margin}" y="{margin}" width="{size}" height="{size}" rx="{radius}" fill="url(#night)"/>'
               f'<g transform="translate(512 512) scale({scale}) translate(-512 -548)">{picture(small)}</g>')


def menu_bar():
    eyes = "".join(f" M {x - 42} 560 a 42 58 0 1 0 84 0 a 42 58 0 1 0 -84 0 Z" for x in (442, 582))
    body = f'<path fill-rule="evenodd" d="{ghost(168, 770)}{eyes}" fill="#000"/>' + headphones("#000", 42, 230, 80)
    return svg(body, "202 246 620 620", "")


def render(browser, source, size, folder):
    """Renders at 1024 and scales down, because browsers refuse very small windows."""
    big = folder / f"{source.stem}.png"
    if not big.exists():
        page = folder / f"{source.stem}.html"
        page.write_text(f'<body style="margin:0"><img src="{source.as_uri()}" width="1024" height="1024" style="display:block">')
        subprocess.run([browser, "--headless=new", "--disable-gpu", "--no-first-run", "--hide-scrollbars",
                        f"--user-data-dir={folder / 'profile'}", "--default-background-color=00000000",
                        "--force-device-scale-factor=1", "--window-size=1024,1024", f"--screenshot={big}", page.as_uri()],
                       check=True, capture_output=True, timeout=60)
    image = Image.open(big).convert("RGBA")
    assert image.size == (1024, 1024)
    return image if size == 1024 else image.resize((size, size), Image.LANCZOS)


def main():
    drawings = {
        "ghostmedia-macos": tile(100, 186, 1.0, False), "ghostmedia-macos-small": tile(100, 186, 1.12, True),
        "ghostmedia-windows": tile(16, 220, 1.22, False), "ghostmedia-windows-small": tile(16, 220, 1.36, True),
        "ghostmedia-menubar": menu_bar(),
    }
    for name, drawing in drawings.items():
        (HERE / f"{name}.svg").write_text(drawing, newline="\n")
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as temporary:
        folder = pathlib.Path(temporary)

        def draw(kind, size):
            # Small sizes use a simpler drawing with larger eyes and no mouth.
            name = f"ghostmedia-{kind}" + ("-small" if size <= 64 else "")
            return render(sys.argv[1], HERE / f"{name}.svg", size, folder)

        sizes = (16, 20, 24, 32, 40, 48, 64, 128, 256)
        images = [draw("windows", size) for size in sizes]
        images[-1].save(HERE / "ghostmedia.ico", sizes=[(size, size) for size in sizes], append_images=images[:-1])
        iconset = HERE / "GhostMedia.iconset"  # iconutil -c icns GhostMedia.iconset
        iconset.mkdir(exist_ok=True)
        for size in (16, 32, 128, 256, 512):
            draw("macos", size).save(iconset / f"icon_{size}x{size}.png", optimize=True)
            draw("macos", size * 2).save(iconset / f"icon_{size}x{size}@2x.png", optimize=True)
        for scale in (1, 2, 3):
            suffix = "" if scale == 1 else f"@{scale}x"
            render(sys.argv[1], HERE / "ghostmedia-menubar.svg", 18 * scale, folder).save(HERE / f"MenuBarTemplate{suffix}.png")


if __name__ == "__main__":
    main()
