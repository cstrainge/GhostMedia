"""Draws the installer's side image and banner from the icon's artwork. Needs Pillow and Edge or Chrome.

    python WinDevice/installer/artwork.py <path to msedge.exe or chrome.exe>
"""
import pathlib
import subprocess
import sys
import tempfile

from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "assets" / "icon"))
import generate  # noqa: E402

SCALE = 2  # Windows Installer scales the images to its dialogs, so this stays sharp on dense screens.
PANEL = 164  # The dialogs' text starts at about 180.


def side():
    """The panel beside the first and last pages. The rest stays white, behind the text."""
    waves = "".join(
        f'<path d="M {82 - r * 0.77:.1f} {170 - r * 0.64:.1f} A {r} {r} 0 0 0 {82 - r * 0.77:.1f} {170 + r * 0.64:.1f}'
        f' M {82 + r * 0.77:.1f} {170 - r * 0.64:.1f} A {r} {r} 0 0 1 {82 + r * 0.77:.1f} {170 + r * 0.64:.1f}"'
        f' fill="none" stroke="#43E8D0" stroke-width="2.4" stroke-linecap="round" opacity="{opacity}"/>'
        for r, opacity in ((74, 0.6), (89, 0.34), (104, 0.16)))
    stars = "".join(f'<circle cx="{x}" cy="{y}" r="{r}" fill="#DCE8FF" opacity="{o}"/>' for x, y, r, o in (
        (22, 26, 1.3, 0.9), (58, 58, 0.9, 0.6), (118, 22, 1.0, 0.7), (143, 62, 1.4, 0.85), (92, 40, 0.8, 0.5),
        (18, 92, 0.9, 0.5), (147, 104, 0.8, 0.5), (34, 246, 0.9, 0.45), (134, 240, 1.1, 0.55)))
    return generate.svg(
        f'<rect width="493" height="312" fill="#FFF"/><rect width="{PANEL}" height="312" fill="url(#night)"/>{stars}'
        f'<clipPath id="panel"><rect width="{PANEL}" height="312"/></clipPath><g clip-path="url(#panel)">{waves}</g>'
        f'<ellipse cx="82" cy="236" rx="34" ry="5" fill="#060B2B" opacity="0.45"/>'
        f'<g transform="translate(82 164) scale(0.2) translate(-512 -548)">{generate.picture(False)}</g>'
        f'<text x="82" y="284" text-anchor="middle" font-family="Segoe UI" font-weight="600" font-size="20" fill="#FFF">'
        f'Ghost<tspan fill="#6BFAE3">Media</tspan></text>', "0 0 493 312")


def banner():
    """The strip above the other pages, which have their own title on its left."""
    icon = (f'<rect x="16" y="16" width="992" height="992" rx="220" fill="url(#night)"/>'
            f'<g transform="translate(512 512) scale(1.22) translate(-512 -548)">{generate.picture(False)}</g>')
    return generate.svg(f'<rect width="493" height="58" fill="#FFF"/><g transform="translate(439 7) scale(0.043)">{icon}</g>',
                        "0 0 493 58")


def main():
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as temporary:
        folder = pathlib.Path(temporary)
        for name, drawing, height in (("side", side(), 312), ("banner", banner(), 58)):
            page = folder / f"{name}.html"
            page.write_text(f'<body style="margin:0"><div style="width:493px;height:{height}px">{drawing}</div>', encoding="utf-8")
            shot = folder / f"{name}.png"
            subprocess.run([sys.argv[1], "--headless=new", "--disable-gpu", "--no-first-run", "--hide-scrollbars",
                            f"--user-data-dir={folder / 'profile'}", f"--force-device-scale-factor={SCALE}",
                            "--window-size=600,400", f"--screenshot={shot}", page.as_uri()],
                           check=True, capture_output=True, timeout=60)
            Image.open(shot).convert("RGB").crop((0, 0, 493 * SCALE, height * SCALE)).save(HERE / f"{name}.bmp")


main()
