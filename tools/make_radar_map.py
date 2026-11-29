#!/usr/bin/env python3
"""Street map behind the radar screen, centred on home.

Dark map in the style of the home display's AIRSPACE card: near-black land,
faint roads, dark water, grey town names, an 8 nm ring, a dashed 4 nm ring and
a house marker. Map data: OpenStreetMap via the Overpass API (cached).

Home comes from the relay's GET /home (its HOME_LOCATION), read with the device
credentials in secrets/. The coordinates are never printed. The output header
and the cached extract describe where home is, so both stay out of git:
components/app_clock/radar_map.h is git-ignored, the extract lives in secrets/.
Without the header the firmware draws the rings on plain black.

    python3 tools/make_radar_map.py            # fetch (or reuse) the extract, render
    python3 tools/make_radar_map.py --refetch  # fetch the extract again
"""
import argparse
import json
import math
import os
import sys
import urllib.parse
import urllib.request

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SECRETS = os.path.join(ROOT, "secrets")
CACHE = os.path.join(SECRETS, "radar_map_osm.json")
OUT = os.path.join(ROOT, "components", "app_clock", "radar_map.h")
FONT = os.path.join(ROOT, "components", "app_buddy", "ui", "fonts", "DejaVuSans.ttf")
FONT_B = os.path.join(ROOT, "components", "app_buddy", "ui", "fonts", "DejaVuSans-Bold.ttf")

N = 480                 # screen
C = N / 2
PPN = 25.0              # px per nautical mile: the 8 nm ring at r = 200 (radar_face.c RADAR_PPN)
SS = 3                  # supersampling
EXTENT_NM = 14.5        # corners are 13.6 nm out
UA = "grok-desk-buddy-map/1.0 (one-off render for a private desk display)"


def relay_home():
    url = open(os.path.join(SECRETS, "relay_url")).read().strip().rstrip("/") + "/home"
    tok = open(os.path.join(SECRETS, "relay_token")).read().strip()
    req = urllib.request.Request(url, headers={"Authorization": "Bearer " + tok, "User-Agent": UA})
    d = json.load(urllib.request.urlopen(req, timeout=20))
    if not d.get("ok"):
        sys.exit("relay /home: " + str(d.get("error")))
    return d["lat"], d["lon"]


def fetch_osm(lat, lon):
    dlat = EXTENT_NM / 60
    dlon = EXTENT_NM / (60 * math.cos(math.radians(lat)))
    bb = f"{lat - dlat:.4f},{lon - dlon:.4f},{lat + dlat:.4f},{lon + dlon:.4f}"
    q = f"""[out:json][timeout:90];
(
  way["highway"~"^(motorway|trunk|primary|secondary)$"]({bb});
  way["natural"="water"]({bb});
  relation["natural"="water"]({bb});
  way["waterway"="riverbank"]({bb});
  node["place"~"^(city|town)$"]({bb});
);
out geom;"""
    req = urllib.request.Request("https://overpass-api.de/api/interpreter",
                                 data=urllib.parse.urlencode({"data": q}).encode(),
                                 headers={"User-Agent": UA})
    return json.load(urllib.request.urlopen(req, timeout=120))


def render(lat0, lon0, els):
    S = SS
    img = Image.new("RGB", (N * S, N * S), (6, 7, 9))
    d = ImageDraw.Draw(img)
    k = math.cos(math.radians(lat0))
    P = lambda la, lo: ((C + (lo - lon0) * 60 * k * PPN) * S, (C - (la - lat0) * 60 * PPN) * S)
    water, inner = (17, 27, 36), (6, 7, 9)
    for e in els:
        if e["type"] == "way" and "highway" not in e.get("tags", {}) and len(e.get("geometry", [])) > 2:
            d.polygon([P(g["lat"], g["lon"]) for g in e["geometry"]], fill=water)
    for e in els:
        if e["type"] == "relation":
            for m in e.get("members", []):
                if m.get("type") == "way" and len(m.get("geometry", [])) > 2:
                    d.polygon([P(g["lat"], g["lon"]) for g in m["geometry"]],
                              fill=water if m.get("role") != "inner" else inner)
    style = {"secondary": ((32, 33, 37), 1.1), "primary": ((44, 45, 50), 1.5),
             "trunk": ((60, 61, 67), 2.1), "motorway": ((68, 70, 76), 2.4)}
    for cls in ("secondary", "primary", "trunk", "motorway"):
        col, w = style[cls]
        for e in els:
            if e["type"] == "way" and e.get("tags", {}).get("highway") == cls:
                d.line([P(g["lat"], g["lon"]) for g in e["geometry"]], fill=col, width=max(1, int(w * S)), joint="curve")
    ft = ImageFont.truetype(FONT, 14 * S)
    for e in els:
        if e["type"] == "node" and e.get("tags", {}).get("name"):
            x, y = P(e["lat"], e["lon"])
            if math.hypot(x / S - C, y / S - C) < 48 or not (30 < x / S < N - 30 and 20 < y / S < N - 20):
                continue
            d.text((x, y), e["tags"]["name"], font=ft, fill=(112, 114, 120), anchor="mm")
    # Rings, cross-hair, labels and the house: on top of the map.
    ov = Image.new("RGBA", img.size, (0, 0, 0, 0))
    o = ImageDraw.Draw(ov)
    r8, r4 = 8 * PPN * S, 4 * PPN * S
    o.line([C * S, C * S - r8, C * S, C * S + r8], fill=(255, 255, 255, 18), width=S)
    o.line([C * S - r8, C * S, C * S + r8, C * S], fill=(255, 255, 255, 18), width=S)
    o.ellipse([C * S - r8, C * S - r8, C * S + r8, C * S + r8], outline=(0, 229, 255, 150), width=int(2 * S))
    for a in range(0, 360, 8):
        o.arc([C * S - r4, C * S - r4, C * S + r4, C * S + r4], a, a + 4, fill=(255, 255, 255, 40), width=int(1.4 * S))
    o.ellipse([C * S - 12 * S, C * S - 12 * S, C * S + 12 * S, C * S + 12 * S], fill=(0, 229, 255, 48))
    img = Image.alpha_composite(img.convert("RGBA"), ov).convert("RGB")
    d = ImageDraw.Draw(img)
    fb = ImageFont.truetype(FONT_B, 14 * S)
    a = math.radians(45)
    d.text(((C + r8 / S * math.sin(a) + 22) * S, (C - r8 / S * math.cos(a) - 9) * S), "8 nm", font=fb, fill=(0, 200, 225), anchor="mm")
    d.text((C * S, (C - r8 / S - 13) * S), "N", font=fb, fill=(140, 140, 140), anchor="mm")
    d.text((C * S, (N - 9) * S), "© OpenStreetMap", font=ImageFont.truetype(FONT, 10 * S), fill=(80, 80, 84), anchor="mm")
    s = 0.82 * S
    d.polygon([(C * S + x * s, C * S + y * s) for x, y in [(0, -11), (10, -2), (7, -2), (7, 9), (-7, 9), (-7, -2), (-10, -2)]],
              fill=(240, 240, 240))
    return img.resize((N, N), Image.LANCZOS)


def write_header(img):
    q = img.quantize(colors=256, method=Image.MEDIANCUT, dither=Image.NONE)
    pal = q.getpalette()[:256 * 3]
    pal += [0] * (256 * 3 - len(pal))
    idx = q.tobytes()
    with open(OUT, "w") as f:
        f.write("/* Generated by tools/make_radar_map.py: street map around home (c) OpenStreetMap contributors.\n"
                " * Shows where home is: git-ignored, never commit. */\n#pragma once\n#include <stdint.h>\n")
        f.write("#define RADAR_MAP_W 480\n")
        f.write("static const uint16_t radar_map_pal[256] = {")
        for i in range(256):
            r, g, b = pal[3 * i:3 * i + 3]
            v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
            f.write(("\n    " if i % 12 == 0 else "") + f"0x{v:04X},")
        f.write("\n};\nstatic const uint8_t radar_map_idx[480 * 480] = {")
        for i, v in enumerate(idx):
            f.write(("\n    " if i % 32 == 0 else "") + f"{v},")
        f.write("\n};\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--refetch", action="store_true")
    ap.add_argument("--png", help="also save a preview PNG here")
    a = ap.parse_args()
    lat, lon = relay_home()
    if a.refetch or not os.path.exists(CACHE):
        data = fetch_osm(lat, lon)
        with open(CACHE, "w") as f:
            json.dump(data, f)
    els = json.load(open(CACHE))["elements"]
    img = render(lat, lon, els)
    if a.png:
        img.save(a.png)
    write_header(img)
    print(f"radar map: {len(els)} map elements -> {os.path.relpath(OUT, ROOT)}")


if __name__ == "__main__":
    main()
