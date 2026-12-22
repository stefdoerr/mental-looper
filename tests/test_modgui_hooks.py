#!/usr/bin/env python3
"""
Regression guard for the MOD pedal face (plugins/MentalLooper/modgui/), in the style of ~/Fun/boreas's.

mod-ui and script-mental-looper.js find every control by its mod-role / mod-port-symbol / data-* attributes, and mod-ui's
own CSS has traps a restyle walks into (forced fonts, stylesheets that outlive their plugin version, a z-index-20
footswitch, a shadow on the first child div). This pins all of that, plus the baked head and the static defaults the
face shows before its script runs.

Run: python3 tests/test_modgui_hooks.py   (part of `make test-modgui`)
"""

import os
import re
import sys

ROOT   = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLUGIN = os.path.join(ROOT, "plugins", "MentalLooper")
MODGUI = os.path.join(PLUGIN, "modgui")
read   = lambda f: open(os.path.join(MODGUI, f), encoding="utf-8").read()
html   = read("icon-mental-looper.html")
js     = read("script-mental-looper.js")
ttl    = open(os.path.join(PLUGIN, "modgui.ttl"), encoding="utf-8").read()
# The stylesheet is a Mustache template: swap {{{cns}}}/{{{ns}}} out so their braces don't confuse the rule parser.
css    = re.sub(r"/\*.*?\*/", "", read("stylesheet-mental-looper.css"), flags=re.DOTALL) \
           .replace("{{{cns}}}", "__CNS__").replace("{{{ns}}}", "")
SCOPE  = ".ml-pedal__CNS__"

KEY_PORTS = ["stop_play", "undo", "redo", "clear_track", "clear_all"]
ROLES     = {"drag-handle", "bypass", "bypass-light", "input-audio-port", "output-audio-port"}
POS       = {"pos_1", "pos_2", "pos_3", "pos_4"}
OUTPUTS   = {"progress", "progress_loops", "looper", "take_secs", "song_step"} | POS


def tags(attr_re):
    return [t for t in re.findall(r"<[a-zA-Z][^>]*>", html) if re.search(attr_re, t)]


def attr(tag, name):
    m = re.search(r"\b" + name + r'="([^"]*)"', tag)
    return m.group(1) if m else None


def classes(tag):
    return (attr(tag, "class") or "").split()


def css_rules():
    """(selector, body) of every plain rule (inside @media too; @font-face/@keyframes skipped)."""
    flat = re.sub(r"@keyframes[^{]*\{(?:[^{}]*\{[^{}]*\})*[^{}]*\}", "", css)
    return [(sel.strip(), body) for sel, body in re.findall(r"([^{}]+)\{([^{}]*)\}", flat)
            if not sel.strip().startswith("@")]


def button(attr_name, value):
    m = re.search(r'(<button[^>]*\b' + attr_name + '="' + value + r'"[^>]*>)(.*?)</button>', html, re.DOTALL)
    assert m, f"no button with {attr_name}={value}"
    return m.group(1), m.group(2)


def test_roles():
    roles = {attr(t, "mod-role") for t in tags(r"mod-role=")}
    assert ROLES <= roles, f"missing roles {ROLES - roles}"


def test_keys_carry_their_ports():
    keys = [attr(t, "data-port") for t in tags(r'class="[^"]*\bml-key\b') if attr(t, "data-port")]
    assert keys == KEY_PORTS, keys


def test_root_scoped_and_no_shadow():
    # pedals.css: #pedalboard-dashboard > .mod-pedal > div:first-child:not(.mod-no-shadow); mod-ui's own wrapper is
    # the .mod-pedal there, so its first child is OUR root.
    root = re.search(r'<div class="([^"]*)"', html).group(1).split()
    assert "ml-pedal{{{cns}}}" in root and "ml-pedal" not in root, root
    assert "mod-no-shadow" in root, f"root div needs mod-no-shadow: {root}"


def test_no_old_class_names():
    used = set(" ".join(re.findall(r'class="([^"]*)"', html)).split())
    assert not [c for c in used if c.startswith("ouroboros")], used


def test_no_ids():
    assert not re.search(r"\sid=", re.sub(r"<!--.*?-->", "", html, flags=re.DOTALL)), "two pedals on a page would share an id"


def test_styles_scoped_to_this_plugin_version():
    for sel, _ in css_rules():
        for part in sel.split(","):
            assert part.strip().startswith(SCOPE), f"unscoped selector: {part.strip()!r}"
    for name in re.findall(r"@(?:keyframes|property)\s+([\w-]+)", css):
        assert name.startswith("ml") and "__CNS__" in name, f"global name must be ml-prefixed with {{{{{{cns}}}}}}: {name}"


def test_fonts_beat_modui_important():
    decls = [(sel, d) for sel, body in css_rules() for d in re.findall(r"font-family:[^;]*", body)]
    assert decls, "no font-family declarations"
    for sel, d in decls:
        assert d.rstrip().endswith("!important"), f"{sel}: {d}"
        assert "MentalLooper" in d, f"{sel}: bundled family names only: {d}"


def test_footswitch_z_index_pinned():
    zs = [body for sel, body in css_rules() if ".mod-footswitch" in sel and "z-index" in body]
    assert zs and "!important" in zs[-1], "set .mod-footswitch z-index with !important"


def test_animations_compositor_only():
    blocks = re.findall(r"@keyframes\s+[\w-]+\s*\{((?:[^{}]*\{[^{}]*\})*[^{}]*)\}", css)
    assert blocks, "no keyframes found"
    for b in blocks:
        props = set(re.findall(r"([\w-]+)\s*:", re.sub(r"[\d.,%\s]+\{", "{", b)))
        assert props <= {"transform", "opacity"}, f"animates {props - {'transform', 'opacity'}}"


def test_head_baked():
    m = re.search(r"<!-- ml-head:begin -->(.*?)<!-- ml-head:end -->", html, re.DOTALL)
    assert m, "head markers missing"
    head = m.group(1)
    assert '<svg class="ml-head"' in head
    for g in ("ml-m-grit", "ml-m-wait", "ml-m-scream", "ml-m-dead"):
        assert re.search(r'class="ml-mouth ' + g + '"', head), g
    assert len(re.findall(r'class="ml-spin"', head)) == 2
    assert "clipPath" not in head and "<text" in head


def test_monitored_outputs():
    m = re.search(r"modgui:monitoredOutputs((?:\s*\[\s*lv2:symbol\s*\"[^\"]+\"\s*\]\s*,?)+)", ttl)
    assert m, "no modgui:monitoredOutputs"
    assert set(re.findall(r'"([^"]+)"', m.group(1))) == OUTPUTS


def tag_with(cls, attr_name=None, value=None):
    """The opening tag of the first element with class cls (and attr_name=value)."""
    for t in tags(r'class="[^"]*\b' + re.escape(cls) + r'\b'):
        if cls in classes(t) and (attr_name is None or attr(t, attr_name) == value):
            return t
    raise AssertionError(f"no .{cls}" + (f"[{attr_name}={value}]" if attr_name else ""))


def inner(tag):
    """The HTML of the div that opens with tag, up to its matching </div>."""
    start = html.index(tag)
    depth = 0
    for m in re.finditer(r"<(/?)div\b", html[start:]):
        depth += -1 if m.group(1) else 1
        if not depth:
            return html[start:start + m.start()]
    raise AssertionError(f"unclosed {tag}")


def test_lanes_and_parts():
    lanes = [t for t in tags(r'class="[^"]*\bml-lane\b') if "ml-lane" in classes(t)]
    assert [attr(t, "data-track") for t in lanes] == ["1", "2", "3", "4"], lanes
    for t in lanes:
        body = inner(t)
        for c in ("ml-tn", "ml-tstate", "ml-stereo", "ml-wv", "ml-stamp", "ml-meta", "ml-empty", "ml-on", "ml-vol",
                  "ml-pan", "ml-fill", "ml-val"):
            assert re.search(r'class="(?:[^"]* )?' + c + r'[ "]', body), f"{t} has no .{c}"
        assert "<canvas" in body, f"{t} has no canvas"
    parts = [attr(t, "data-part") for t in tags(r'class="[^"]*\bml-pt\b') if "ml-pt" in classes(t)]
    assert parts == ["0", "1", "2", "3"], parts
    for p in parts:
        body = button("data-part", p)[1]
        assert "ml-marks" in body and len(re.findall(r"<s\b", body)) == 4, f"part {p} needs .ml-marks with 4 marks"
    assert len([t for t in tags(r'class="[^"]*\bml-new\b') if "ml-new" in classes(t)]) == 1
    for c in ("ml-parts", "ml-pstate", "ml-song", "ml-tabs", "ml-readout", "ml-ro-time", "ml-ro-pass", "ml-rec",
              "ml-key-label", "ml-grid", "ml-panel", "ml-songsw", "ml-ed-title", "ml-seg", "ml-rep-minus",
              "ml-rep-val", "ml-rep-plus", "ml-ins", "ml-del", "ml-foot", "ml-views"):
        tag_with(c)
    assert [attr(t, "data-view") for t in tags(r"<button[^>]*data-view=")] == ["tracks", "song"]
    seg = inner(tag_with("ml-seg"))
    assert re.findall(r'data-part="(\d)"', seg) == ["0", "1", "2", "3", "4", "5"], seg
    cells = [attr(t, "data-step") for t in tags(r'class="[^"]*\bml-cell\b')]
    assert cells == [str(i) for i in range(1, 17)], cells


def test_views_share_height():
    rules = css_rules()
    views = [b for sel, b in rules if sel == SCOPE + " .ml-views"]
    assert views and re.search(r"display:\s*grid", views[0]), "the views share one grid cell"
    kids = [b for sel, b in rules if sel == SCOPE + " .ml-views > *"]
    assert kids and re.search(r"grid-area:\s*1\s*/\s*1", kids[0]), "both views in grid-area: 1 / 1"
    hidden = [b for sel, b in rules if "data-view" in sel and "visibility" in b]
    assert hidden and all(re.search(r"visibility:\s*hidden", b) and "display" not in b for b in hidden), \
        "the hidden view keeps its box (visibility, not display)"


def test_size():
    body = [b for sel, b in css_rules() if sel == SCOPE][0]
    assert re.search(r"(?<![-\w])width:\s*760px", body) and re.search(r"(?<![-\w])height:\s*551px", body), body
    shot = open(os.path.join(MODGUI, "render_screenshot.py"), encoding="utf-8").read()
    assert "WIDTH, HEIGHT = 760, 551" in shot


def test_static_defaults():
    # What the face shows before its script runs (a fresh pedal, mod-ui's drag-in preview): nothing recorded, the
    # TRACKS view, part A, track 1, every lane empty at 0 dB / centre, and the default song (step 1 A x1, then Loop).
    root = re.search(r'<div class="([^"]*)"([^>]*)>', html)
    assert "ml-st-0" in root.group(1).split(), root.group(1)
    assert 'data-view="tracks"' in root.group(2), root.group(0)
    assert "sel" in classes(button("data-view", "tracks")[0]) and "sel" not in classes(button("data-view", "song")[0])
    assert "sel" in classes(button("data-part", "0")[0])
    assert "sel" in classes(tag_with("ml-lane", "data-track", "1"))
    assert "sel" not in classes(tag_with("ml-lane", "data-track", "2"))
    for n in "1234":
        lane = tag_with("ml-lane", "data-track", n)
        assert "empty" in classes(lane), lane
        body = inner(lane)
        assert re.search(r'class="ml-tstate">EMPTY<', body), n
        assert re.search(r'class="ml-val">0\.0 dB<', body) and re.search(r'class="ml-val">C<', body), n
        assert re.search(r'class="ml-fill" style="[^"]*width:\s*90\.91%', body), n
    assert "edit" in classes(tag_with("ml-cell", "data-step", "1"))
    tag = tag_with("ml-cell", "data-step", "2")
    assert "end" in classes(tag) and "dead" not in classes(tag), tag
    for s in range(3, 17):
        assert "dead" in classes(tag_with("ml-cell", "data-step", str(s))), s
    assert re.search(r'class="ml-rep-val">×1<', html)


def test_script_hooks():
    for p in KEY_PORTS + ["rec", "track", "part", "song", "new_part", "stop_clear", ":bypass"] + sorted(OUTPUTS - POS):
        assert f"'{p}'" in js, f"script must handle {p}"
    for p in ("pos", "on", "volume", "pan"):                # per track: matched as ^p_([1-4])$
        assert re.search(r"\^" + p + r"_\(\[1-4\]\)\$", js), f"script must handle {p}_n"
    assert "#face" in js, "script must take the plugin's #face frames"
    assert "event.icon[0]" in js and "set_port_value" in js


def test_screenshot_fits_info_dialog():
    # mod-ui's plugin info dialog doesn't scale it: wider than its column, it runs under the text and out of the box.
    png = open(os.path.join(MODGUI, "screenshot-mental-looper.png"), "rb").read(32)
    assert int.from_bytes(png[16:20], "big") <= 400


def test_screenshot_has_alpha():
    # RGBA (colour type 6), so the rounded corners sit on MOD's dark dialogs without a white frame.
    for f in ("screenshot-mental-looper.png", "thumbnail-mental-looper.png"):
        png = open(os.path.join(MODGUI, f), "rb").read(32)
        assert png[:8] == b"\x89PNG\r\n\x1a\n" and png[25] == 6, f"{f}: PNG colour type {png[25]} (want 6 = RGBA)"


if __name__ == "__main__":
    failed = 0
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            try:
                fn()
                print("ok  ", name)
            except AssertionError as e:
                failed += 1
                print("FAIL", name, e)
    sys.exit(1 if failed else 0)
