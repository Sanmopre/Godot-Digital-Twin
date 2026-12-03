"""Converts the Yale Bright Star Catalogue (BSC5) into the compact star list used by
the atmosphere sky (godot_digital_twin/addons/cesium_godot/atmosphere/data/bsc5_stars.json).

Usage:
    curl -o bsc5.dat.gz http://tdc-www.harvard.edu/catalogs/bsc5.dat.gz
    python -I tools/make_star_catalog.py bsc5.dat.gz godot_digital_twin/addons/cesium_godot/atmosphere/data/bsc5_stars.json

BSC5: Hoffleit & Warren (1991), 5th revised ed., ~9110 stars to V ~ 6.5, J2000 positions.
Output: {"epoch": "J2000", "stars": [[ra_deg, dec_deg, vmag, r, g, b], ...]}, brightest first.
r, g, b is the linear colour of the star (from B-V), normalised to luminance 1.
"""
import gzip
import json
import math
import sys


def bv_to_temperature(bv: float) -> float:
    # Ballesteros (2012)
    return 4600.0 * (1.0 / (0.92 * bv + 1.7) + 1.0 / (0.92 * bv + 0.62))


def temperature_to_linear_rgb(t: float) -> tuple:
    # Planck spectrum sampled at three wavelengths, then a light desaturation: a cheap
    # approximation of the perceived colour, good enough for points of light.
    def planck(lam_nm: float) -> float:
        lam = lam_nm * 1e-9
        return 1.0 / (lam ** 5 * (math.exp(1.4388e-2 / (lam * t)) - 1.0))
    r, g, b = planck(610.0), planck(550.0), planck(465.0)
    lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
    r, g, b = r / lum, g / lum, b / lum
    k = 0.6  # keep 60 % of the saturation (stars look whiter than their spectra)
    r, g, b = (1 - k) + k * r, (1 - k) + k * g, (1 - k) + k * b
    lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
    return r / lum, g / lum, b / lum


def parse(line: str):
    # Fixed-width format, 1-based byte columns from the BSC5 ReadMe
    try:
        ra = (int(line[75:77]) + int(line[77:79]) / 60.0 + float(line[79:83]) / 3600.0) * 15.0
        sign = -1.0 if line[83] == "-" else 1.0
        dec = sign * (int(line[84:86]) + int(line[86:88]) / 60.0 + int(line[88:90]) / 3600.0)
        vmag = float(line[102:107])
    except (ValueError, IndexError):
        return None  # a few entries (novae, galaxies) have no J2000 position or magnitude
    bv_text = line[109:114].strip()
    bv = float(bv_text) if bv_text else 0.6
    return ra, dec, vmag, bv


def main() -> None:
    src, dst = sys.argv[1], sys.argv[2]
    opener = gzip.open if src.endswith(".gz") else open
    stars = []
    with opener(src, "rt", encoding="ascii", errors="replace") as f:
        for line in f:
            parsed = parse(line.rstrip("\n").ljust(197))
            if parsed is None:
                continue
            ra, dec, vmag, bv = parsed
            r, g, b = temperature_to_linear_rgb(bv_to_temperature(max(-0.4, min(2.0, bv))))
            stars.append([round(ra, 4), round(dec, 4), round(vmag, 2), round(r, 3), round(g, 3), round(b, 3)])
    stars.sort(key=lambda s: s[2])
    with open(dst, "w", encoding="utf-8") as f:
        json.dump({"source": "Yale Bright Star Catalogue, 5th ed. (BSC5)", "epoch": "J2000", "stars": stars}, f, separators=(",", ":"))
    print(f"{len(stars)} stars -> {dst} (brightest V={stars[0][2]}, faintest V={stars[-1][2]})")


if __name__ == "__main__":
    main()
