#!/usr/bin/env python3
"""Settings, Wi-Fi and password scenes in the Vibe Mode style.

Near-black pages, #181818 cards, a round back button, Archivo Expanded titles,
Inter body text, orange accents and Lucide outline icons. Writes
components/app_buddy/ui/{settings,sdisplay,ssound,sabout,wifi,wifipass}.json.

    python3 tools/make_vibe_ui.py
"""
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI = os.path.join(ROOT, "components", "app_buddy", "ui")

BG, CARD, CHIP, KEY = "#080808", "#181818", "#212021", "#212829"
TEXT, SUB, CAPS, ACCENT = "#F7F7F7", "#9C9A9C", "#B5B6BD", "#FF6539"
HEAD = "fonts/Archivo-ExpandedSemiBold.ttf"
BODY = "fonts/Inter-Regular.ttf"
BODY_SB = "fonts/Inter-SemiBold.ttf"
ASCII = "".join(chr(c) for c in range(0x20, 0x7F)) + "·•–"
W = 480


class Scene:
    def __init__(self, name):
        self.name = name
        self.o = []

    def add(self, parent=-1, **kw):
        kw = {"type": kw.pop("type"), "parent": parent, **kw}
        self.o.append(kw)
        return len(self.o) - 1

    def write(self, extra=None):
        d = {"screen": self.name, "w": W, "h": W, "screen_bg": BG, "font": BODY, "default_font_size": 16,
             "swipe": False, "objects": self.o}
        d.update(extra or {})
        with open(os.path.join(UI, self.name + ".json"), "w") as fh:
            json.dump(d, fh, indent=1, ensure_ascii=False)
            fh.write("\n")


def label(s, parent, x, y, w, h, text="", size=18, color=TEXT, font=BODY, bind=None, align="left", **kw):
    d = dict(type="label", x=x, y=y, w=w, h=h, text=text, font=font, font_size=size, fg_color=color,
             text_align=align, overflow="ellipsis", **kw)
    if bind:
        d.update(name=bind, bind=bind, font_charset=ASCII)
    return s.add(parent, **d)


def icon(s, parent, x, y, name, size=24):
    return s.add(parent, type="image", x=x, y=y, w=size, h=size, image=f"assets/icons/{name}.svg")


def call(cb, arg=0):
    return dict(callback=cb, events=[{"event": "click", "action": "call", "arg": arg}])


def header(s, parent, title, back):
    """Round back button + title, as on every Vibe Mode page."""
    b = s.add(parent, type="button", x=16, y=24, w=48, h=48, text="", radius=24, bg_color=KEY, fg_color=TEXT,
              **back)
    icon(s, b, 12, 12, "chevron-left-w")
    label(s, parent, 80, 30, 380, 36, title, size=27, font=HEAD)


def row(s, parent, y, ico, title, sub_bind=None, sub_text="", action=None, chevron=True, h=80, name=None):
    """Card row: icon chip, title, grey subtitle, chevron. A transparent button on
    top of the card takes the tap (labels over it don't block taps)."""
    card = s.add(parent, type="container", x=16, y=y, w=448, h=h, radius=16, bg_color=CARD)
    if action:
        s.add(card, type="button", x=0, y=0, w=448, h=h, text="", radius=16, bg_color="#00000000",
              fg_color=TEXT, **({"name": name} if name else {}), **action)
    chip = s.add(card, type="container", x=16, y=(h - 48) // 2, w=48, h=48, radius=24, bg_color=CHIP)
    icon(s, chip, 12, 12, ico + "-w")
    label(s, card, 80, h // 2 - 27, 300, 28, title, size=19, font=BODY_SB)
    label(s, card, 80, h // 2 + 3, 330, 24, sub_text, size=16, color=SUB, bind=sub_bind)
    if chevron:
        icon(s, card, 410, (h - 22) // 2, "chevron-right-g", 22)
    return card


def caps(s, parent, y, text):
    label(s, parent, 20, y, 440, 22, text, size=15, color=CAPS, font=HEAD)


def segments(s, parent, y, prefix, cb, values):
    """Pill buttons across the page; the C side paints the chosen one white with
    dark text. A value of 0 is "Auto"."""
    n, gap = len(values), 8
    w = (448 - gap * (n - 1)) // n
    for i, v in enumerate(values):
        x = 16 + i * (w + gap)
        b = s.add(parent, type="button", x=x, y=y, w=w, h=52, text="", radius=14, bg_color=KEY,
                  fg_color=TEXT, name=f"{prefix}b{i}", bind=f"{prefix}c{i}", bind_target="color", font_charset="0",
                  **call(cb, v))
        label(s, b, 0, 13, w, 26, f"{v}%" if v else "Auto", size=17 if n > 5 else 19, font=BODY_SB, align="center",
              name=f"{prefix}t{i}", bind=f"{prefix}t{i}", bind_target="color", font_charset="0123456789%Auto")


def toggle_row(s, parent, y, ico, title, sub, name, h=76, sub_bind=None):
    card = row(s, parent, y, ico, title, sub_bind=sub_bind, sub_text=sub, chevron=False, h=h)
    s.add(card, type="toggle", name=name, x=366, y=(h - 36) // 2, w=64, h=36, bg_color="#3A3A3C", fg_color=ACCENT,
          **{"callback": name, "events": [{"event": "click", "action": "call", "arg": 0}]})


def settings():
    """Settings list plus one scene per page. StackView push/pop is rejected with
    INVALID_STATE in GSP 1.5.1 (even its own example), so the C side switches scenes."""
    s = Scene("settings")
    header(s, -1, "Settings", call("sdone"))
    row(s, -1, 96, "wifi", "Wi-Fi", "swifi", action=call("swifib"))
    row(s, -1, 184, "monitor", "Display & Haptics", "sdisp", action=call("sdispb"))
    row(s, -1, 272, "volume-2", "Sound & Voice", "ssnd", action=call("ssndb"))
    row(s, -1, 360, "info", "About", sub_text="Version, network, battery", action=call("sabtb"))
    s.write()

    s = Scene("sdisplay")
    header(s, -1, "Display & Haptics", call("dback"))
    caps(s, -1, 96, "BRIGHTNESS")
    segments(s, -1, 126, "sb", "sbr", [0, 20, 40, 60, 80, 100])
    toggle_row(s, -1, 196, "moon", "Dim at night", "10 PM to 6 AM", "sdim", h=68)
    toggle_row(s, -1, 272, "eye", "Motion Wake", "Dims when no one is around", "smot", h=68, sub_bind="smots")
    toggle_row(s, -1, 348, "vibrate", "Haptic Feedback", "Feedback for active controls", "shap", h=68)
    s.write()

    s = Scene("ssound")
    header(s, -1, "Sound & Voice", call("vback"))
    caps(s, -1, 96, "VOLUME")
    segments(s, -1, 126, "sv", "svol", [20, 40, 60, 80, 100])
    caps(s, -1, 196, "VOICE")
    toggle_row(s, -1, 224, "mic", "Hey Grok", "Listen for the wake word", "swake")
    s.write()

    s = Scene("sabout")
    header(s, -1, "About", call("aback"))
    card = s.add(type="container", x=16, y=96, w=448, h=4 * 52 + 8, radius=16, bg_color=CARD)
    for i, (k, b) in enumerate([("Version", "sver"), ("Network", "snet"), ("Battery", "sbat"), ("Up", "sup")]):
        y = 4 + i * 52
        label(s, card, 18, y + 14, 120, 24, k, size=16, color=SUB)
        label(s, card, 130, y + 14, 300, 24, "", size=16, bind=b, align="right")
        if i < 3:
            s.add(card, type="container", x=18, y=y + 51, w=412, h=1, bg_color="#2A2A2A")
    label(s, -1, 20, 330, 440, 24, "Pull down from the top of any screen for Settings.", size=15,
          color=SUB, align="center")
    s.write()


def wifi():
    """Vibe Mode layout: the network you're on in its own card, then the others."""
    s = Scene("wifi")
    header(s, -1, "Wi-Fi", call("wback"))
    b = s.add(type="button", x=416, y=24, w=48, h=48, text="", radius=24, bg_color=KEY, fg_color=TEXT,
              name="wscan", **call("wscan"))
    icon(s, b, 13, 13, "refresh-cw-w", 22)
    b = s.add(type="button", x=360, y=24, w=48, h=48, text="", radius=24, bg_color=KEY, fg_color=TEXT,
              name="wphone", **call("wphone"))
    icon(s, b, 13, 13, "bluetooth-w", 22)
    cur = s.add(type="container", x=16, y=88, w=448, h=58, radius=14, bg_color=CARD, name="wcv", bind="wcv",
                bind_target="visible", hidden=True)
    icon(s, cur, 16, 17, "wifi-w", 24)
    label(s, cur, 54, 6, 380, 26, "", size=19, font=BODY_SB, bind="wcn")
    label(s, cur, 54, 31, 290, 22, "", size=15, color=SUB, bind="wcip")
    f = s.add(cur, type="button", x=350, y=14, w=84, h=30, text="", radius=15, bg_color="#2E3335",
              fg_color=ACCENT, name="wforgetb", **call("wforget", -1))
    label(s, f, 0, 4, 84, 22, "Forget", size=17, font=BODY_SB, color=ACCENT, align="center", bind="wfgt")
    label(s, -1, 24, 152, 432, 20, "", size=15, color=SUB, bind="wstat")
    for i in range(6):
        y = 176 + i * 50
        card = s.add(type="container", x=16, y=y, w=448, h=46, radius=12, bg_color=CARD, name=f"wv{i}",
                     bind=f"wv{i}", bind_target="visible", hidden=True)
        s.add(card, type="button", x=0, y=0, w=448, h=46, text="", radius=12, bg_color="#00000000",
              fg_color=TEXT, name=f"wrow{i}", callback="wrow",
              events=[{"event": "click", "action": "call", "arg": i},
                      {"event": "long", "action": "call", "arg": 100 + i}])   # long-press: forget
        icon(s, card, 16, 12, "wifi-w", 22)
        label(s, card, 52, 3, 280, 24, "", size=17, font=BODY_SB, bind=f"wn{i}")
        label(s, card, 52, 25, 300, 18, "", size=13, color=SUB, bind=f"ws{i}")
        icon(s, card, 418, 13, "chevron-right-g", 20)
    s.write()


def phone():
    """Wi-Fi setup from a phone over Bluetooth (Espressif's provisioning app)."""
    s = Scene("sble")
    header(s, -1, "Phone Setup", call("bback"))
    card = s.add(type="container", x=16, y=88, w=448, h=180, radius=16, bg_color=CARD)
    for i, t in enumerate(["Open the ESP BLE Provisioning app", "Connect to this buddy:", "Enter the code below"]):
        y = 14 + i * 56
        label(s, card, 18, y, 24, 26, str(i + 1), size=17, font=BODY_SB, color=ACCENT)
        label(s, card, 50, y, 380, 26, t, size=17, font=BODY_SB)
    label(s, card, 50, 98, 380, 26, "", size=16, color=SUB, bind="bname")
    label(s, -1, 16, 286, 448, 60, "", size=52, font=HEAD, align="center", bind="bcode",
          font_charset="0123456789 -")
    label(s, -1, 16, 360, 448, 24, "", size=16, color=SUB, align="center", bind="bstat")
    icon(s, -1, 224, 400, "bluetooth-o", 32)
    s.write()


def wifipass():
    s = Scene("wifipass")
    header(s, -1, "", call("pcancel"))
    label(s, -1, 80, 30, 380, 36, "", size=27, font=HEAD, bind="pname")
    box = s.add(type="container", x=16, y=88, w=448, h=56, radius=14, bg_color=CARD)
    s.add(box, type="label", name="ppass", bind="ppass", bind_target="text", x=18, y=12, w=410, h=32, text="",
          input=True, font=BODY_SB, font_size=19, fg_color=TEXT, font_charset=ASCII, overflow="ellipsis")
    label(s, -1, 20, 150, 440, 20, "", size=14, color=SUB, bind="phint", align="center")
    s.add(type="keyboard", name="pkb", x=0, y=172, w=W, h=308, font=BODY_SB, font_size=19, bg_color=BG,
          fg_color=TEXT, key_color=KEY, function_color="#2E3335",
          function_text_color=TEXT, delete_color="#2E3335", delete_text_color=TEXT, space_color=KEY,
          space_text_color=TEXT, ok_color=ACCENT, ok_text_color=TEXT, key_radius=10)
    s.write({"font_charset": ASCII})


if __name__ == "__main__":
    settings()
    wifi()
    wifipass()
    phone()
    print("wrote settings, sdisplay, ssound, sabout, wifi, wifipass, sble")
