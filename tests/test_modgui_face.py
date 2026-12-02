#!/usr/bin/env python3
"""
The face script (plugins/MentalLooper/modgui/script-mental-looper.js) in a real browser, against the real template and
stylesheet: start and change events shaped as mod-ui sends them, pointer and wheel input from Playwright, port writes
recorded from funcs.set_port_value.

Run: make test-modgui   (CHROME=google-chrome uv run --quiet --with playwright python3 tests/test_modgui_face.py)
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "plugins", "MentalLooper", "modgui"))
import render_screenshot as rs  # noqa: E402

# The plugin's defaults for every input the face sees at start (mod-ui sends them all, :bypass included).
DEFAULTS = {"rec": 0, "stop_clear": 0, "track": 1, "onoff": 0, "volume": 0, "pan": 0, "undo": 0, "redo": 0,
            "clear_track": 0, "clear_all": 0, "stop_play": 0, "part": 0, "song": 0, "new_part": 0, ":bypass": 0}
for n in range(1, 5):
    DEFAULTS["on_%d" % n], DEFAULTS["volume_%d" % n], DEFAULTS["pan_%d" % n] = 1, 0, 0
for s in range(1, 17):
    DEFAULTS["step%d_part" % s] = 0 if s == 1 else 4
    DEFAULTS["step%d_repeats" % s] = 1

HARNESS = """
window.writes = [];
const host = document.querySelector('.pedal-host');
window.funcs = { set_port_value: (s, v) => writes.push([s, v, performance.now()]) };
window.ev = o => mlFace(Object.assign({ icon: [host] }, o), funcs);
window.chg = (symbol, value) => ev({ type: 'change', symbol, value });
window.start = over => ev({ type: 'start', ports: Object.entries(Object.assign({}, %s, over || {}))
    .map(([symbol, value]) => ({ symbol, value })) });
"""

BROWSER = None


def face(**over):
    """A fresh page with the face started; over: start-port values (`bypass` for :bypass)."""
    if "bypass" in over:
        over[":bypass"] = over.pop("bypass")
    import json
    tab = rs.load(BROWSER, HARNESS % json.dumps(DEFAULTS) + "start(%s);" % json.dumps(over))
    return tab


def chg(t, sym, v):
    t.evaluate("([s, v]) => chg(s, v)", [sym, v])


def writes(t):
    return t.evaluate("() => writes")


def classes(t, sel):
    return t.evaluate("s => [...document.querySelector(s).classList]", sel)


def has(t, sel, c):
    return c in classes(t, sel)


def centre(t, sel):
    b = t.locator(sel).first.bounding_box()
    return b["x"] + b["width"] / 2, b["y"] + b["height"] / 2


def click(t, sel):
    x, y = centre(t, sel)
    t.mouse.click(x, y)


def shown(t, sel):
    return t.evaluate("s => getComputedStyle(document.querySelector(s)).display !== 'none'", sel)


def spin(t, k):
    return t.evaluate("k => document.querySelectorAll('.ml-spin')[k].getAttribute('transform') || ''", k)


def angle(t, k):
    import re
    m = re.search(r"rotate\((-?[\d.]+)", spin(t, k))
    return float(m.group(1)) % 360 if m else 0.0


ROOT_SEL = ".ml-pedal"


# ---------------------------------------------------------------------------------------------------------------------

def test_looper_states():
    t = face()
    for n in range(6):
        chg(t, "looper", n)
        st = [c for c in classes(t, ROOT_SEL) if c.startswith("ml-st-")]
        assert st == ["ml-st-%d" % n], st


def test_bypass():
    t = face()
    chg(t, ":bypass", 1)
    assert has(t, ROOT_SEL, "ml-off")
    chg(t, ":bypass", 0)
    assert not has(t, ROOT_SEL, "ml-off")
    assert has(face(bypass=1), ROOT_SEL, "ml-off")


def test_bypass_wins_over_state():                      # Review Focus 1
    t = face()
    chg(t, "looper", 3)
    chg(t, ":bypass", 1)
    assert shown(t, ".ml-m-dead") and not shown(t, ".ml-m-scream")
    n = t.evaluate("() => [...document.querySelectorAll('.ml-hd, .ml-mouth, .ml-free')]"
                   ".reduce((n, e) => n + e.getAnimations().length, 0)")
    assert n == 0, n


def test_rec_is_a_fixed_press():
    t = face()
    x, y = centre(t, ".ml-rec")
    t.mouse.move(x, y)
    t.mouse.down()
    assert has(t, ROOT_SEL, "ml-rec-on")
    t.wait_for_timeout(600)
    w = writes(t)
    assert [(s, v) for s, v, _ in w] == [("rec", 1), ("rec", 0)], w
    assert 80 <= w[1][2] - w[0][2] <= 200, w[1][2] - w[0][2]
    assert not has(t, ROOT_SEL, "ml-rec-on")
    t.mouse.up()
    t.wait_for_timeout(150)
    assert len(writes(t)) == 2, writes(t)


def test_keys_hold_at_least_90ms():
    t = face()
    x, y = centre(t, '.ml-key[data-port="undo"]')
    t.mouse.move(x, y)
    t.mouse.down()
    t.mouse.up()
    t.wait_for_timeout(250)
    w = writes(t)
    assert [(s, v) for s, v, _ in w] == [("undo", 1), ("undo", 0)], w
    assert w[1][2] - w[0][2] >= 89, w[1][2] - w[0][2]
    t.evaluate("() => writes.length = 0")
    t.mouse.down()
    t.wait_for_timeout(300)
    assert [(s, v) for s, v, _ in writes(t)] == [("undo", 1)]
    assert has(t, '.ml-key[data-port="undo"]', "on")
    t.mouse.up()
    t.wait_for_timeout(30)
    assert [(s, v) for s, v, _ in writes(t)] == [("undo", 1), ("undo", 0)]
    assert not has(t, '.ml-key[data-port="undo"]', "on")


def test_key_released_on_leave():                        # Review Focus 3
    t = face()
    x, y = centre(t, '.ml-key[data-port="clear_track"]')
    t.mouse.move(x, y)
    t.mouse.down()
    t.mouse.move(x, y + 200)                               # off the key (and the pedal)
    t.wait_for_timeout(200)
    assert [(s, v) for s, v, _ in writes(t)] == [("clear_track", 1), ("clear_track", 0)], writes(t)
    assert not has(t, '.ml-key[data-port="clear_track"]', "on")
    t.mouse.up()


def test_eyes_follow_loop():
    t = face()
    chg(t, "looper", 2)
    chg(t, "progress_loops", 1)
    chg(t, "progress", .25)
    assert abs(angle(t, 0) - 90) < .2 and abs(angle(t, 1) - 180) < .2, (spin(t, 0), spin(t, 1))
    chg(t, "looper", 1)
    chg(t, "progress", 0)
    assert abs(angle(t, 0) - 90) < .2, spin(t, 0)
    chg(t, "looper", 2)
    chg(t, "progress_loops", 4)
    chg(t, "progress", .3)
    assert abs(angle(t, 0) - 72) < .2, spin(t, 0)


def test_eyes_hold_on_stop_whatever_the_order():
    # mod-host sends a batch of postponed events newest first: the stop's progress = 0 can come before looper = 1.
    # An Auto Rec arm while stopped (looper 5) holds them too: "as for the state it waits in".
    t = face()
    chg(t, "looper", 2)
    chg(t, "progress_loops", 1)
    chg(t, "progress", .25)
    chg(t, "progress", 0)
    chg(t, "looper", 1)
    assert abs(angle(t, 0) - 90) < .2, spin(t, 0)
    chg(t, "looper", 5)
    chg(t, "progress", 0)
    assert abs(angle(t, 0) - 90) < .2, spin(t, 0)


def test_chin_and_stop_light_follow_ports():
    t = face()
    chg(t, "rec", 1)
    chg(t, "stop_clear", 1)
    assert has(t, ROOT_SEL, "ml-rec-on") and has(t, '.ml-key[data-port="stop_play"]', "on")
    chg(t, "rec", 0)
    chg(t, "stop_clear", 0)
    assert not has(t, ROOT_SEL, "ml-rec-on") and not has(t, '.ml-key[data-port="stop_play"]', "on")


FACE_URI = "http://mental-looper.local/plugins/mental-looper#face"
EMPTY = dict(state=0, stereo=0, layers=0, loops=0, bpl=0, L=[], R=[])


def track(state=2, stereo=0, layers=1, loops=1, bpl=64, n=64, level=100):
    return dict(state=state, stereo=stereo, layers=layers, loops=loops, bpl=bpl, L=[level] * n, R=[level // 2] * n)


def frame(part=0, mask=1, loop_ms=2000, tracks=()):
    """The plugin's #face vector (hmi/FaceFrame.hpp): header, then per track its six fields and bars."""
    v = [1, part, mask, loop_ms]
    for tr in list(tracks) + [EMPTY] * (4 - len(tracks)):
        v += [tr["state"], tr["stereo"], tr["layers"], tr["loops"], tr["bpl"], len(tr["L"])] + tr["L"]
        if tr["stereo"]:
            v += tr["R"]
    return v


def send_frame(t, v):
    t.evaluate("([u, v]) => ev({ type: 'change', uri: u, value: v })", [FACE_URI, v])


def text(t, sel):
    return " ".join(t.evaluate("s => document.querySelector(s).textContent", sel).split())


def lane(n, sel=""):
    return '.ml-lane[data-track="%d"]%s' % (n, (" " + sel) if sel else "")


def drag(t, sel, dx, steps=4):
    x, y = centre(t, sel)
    t.mouse.move(x, y)
    t.mouse.down()
    for k in range(1, steps + 1):
        t.mouse.move(x + dx * k / steps, y)
    t.mouse.up()


def test_stop_play_names_its_action():
    t = face()
    key = '.ml-key[data-port="stop_play"]'
    assert text(t, key + " .ml-key-label") == "▶ PLAY"
    chg(t, "looper", 2)
    assert text(t, key + " .ml-key-label") == "■ STOP" and not has(t, key, "ml-stopping")
    chg(t, "looper", 6)                                    # Stopping: an End of loop or Fade stop runs
    assert text(t, key + " .ml-key-label") == "■ STOP" and has(t, key, "ml-stopping")
    assert has(t, ROOT_SEL, "ml-st-2"), classes(t, ROOT_SEL)   # the head plays on while it stops
    chg(t, "looper", 1)
    assert text(t, key + " .ml-key-label") == "▶ PLAY" and not has(t, key, "ml-stopping")


def test_rec_names_the_track_and_blinks_while_writing():
    t = face()
    assert text(t, ".ml-rec") == "REC / DUB · 1"
    chg(t, "track", 3)
    assert text(t, ".ml-rec") == "REC / DUB · 3"
    for looper, live in ((3, True), (4, True), (2, False), (5, False)):
        chg(t, "looper", looper)
        assert has(t, ".ml-rec", "live") == live, looper


def test_lane_click_selects():
    t = face()
    click(t, lane(3, ".ml-wv"))
    assert [(s, v) for s, v, _ in writes(t)] == [("track", 3)], writes(t)
    assert has(t, lane(3), "sel") and not has(t, lane(1), "sel")
    chg(t, "track", 2)
    assert has(t, lane(2), "sel") and not has(t, lane(3), "sel")


def test_on_toggles():
    t = face()
    click(t, lane(2, ".ml-on"))
    assert [(s, v) for s, v, _ in writes(t)] == [("on_2", 0)], writes(t)   # no track write: ON is not a lane click
    assert has(t, lane(2), "off") and text(t, lane(2, ".ml-on")) == "OFF" and text(t, lane(2, ".ml-tstate")) == "OFF"
    chg(t, "on_2", 1)
    assert not has(t, lane(2), "off") and text(t, lane(2, ".ml-on")) == "ON"


def test_volume_strip_drags():
    t = face()
    drag(t, lane(1, ".ml-vol"), 20)
    vols = [v for s, v, _ in writes(t) if s == "volume_1"]
    assert vols and vols[-1] == 6 and all(v * 2 == int(v * 2) for v in vols), vols
    assert "track" not in [s for s, _, _ in writes(t)], writes(t)
    assert text(t, lane(1, ".ml-vol .ml-val")) == "+6.0 dB"
    t.evaluate("() => writes.length = 0")
    x, y = centre(t, lane(1, ".ml-vol"))
    t.mouse.dblclick(x, y)
    assert [v for s, v, _ in writes(t) if s == "volume_1"][-1:] == [0], writes(t)
    assert text(t, lane(1, ".ml-vol .ml-val")) == "0.0 dB"


def test_pan_strip_drags():
    t = face()
    drag(t, lane(1, ".ml-pan"), -30, steps=6)
    pans = [v for s, v, _ in writes(t) if s == "pan_1"]
    assert pans and pans[-1] == -30 and all(v == int(v) for v in pans), pans
    assert text(t, lane(1, ".ml-pan .ml-val")) == "L30"
    fill = t.evaluate("s => { const f = document.querySelector(s); return [f.style.left, f.style.width]; }",
                      lane(1, ".ml-pan .ml-fill"))
    assert fill == ["35%", "15%"], fill


def test_strips_follow_ports():
    t = face()
    chg(t, "volume_2", -6)
    chg(t, "pan_2", 35)
    assert text(t, lane(2, ".ml-vol .ml-val")) == "−6.0 dB" and text(t, lane(2, ".ml-pan .ml-val")) == "R35"
    w = t.evaluate("s => document.querySelector(s).style.width", lane(2, ".ml-vol .ml-fill"))
    assert abs(float(w.rstrip("%")) - 54 / 66 * 100) < .01, w
    assert text(t, lane(1, ".ml-vol .ml-val")) == "0.0 dB"


def test_frame_sets_lane_states():
    t = face(on_4=0)
    send_frame(t, frame(mask=0b1011, tracks=[track(stereo=1), track(state=1), EMPTY, track()]))
    assert not has(t, lane(1), "empty") and has(t, lane(1), "stereo") and text(t, lane(1, ".ml-tstate")) == "PLAYING"
    assert has(t, lane(2), "rec") and text(t, lane(2, ".ml-tstate")) == "RECORDING"
    assert has(t, lane(3), "empty") and text(t, lane(3, ".ml-tstate")) == "EMPTY"
    assert has(t, lane(4), "off") and text(t, lane(4, ".ml-tstate")) == "OFF"
    send_frame(t, frame(mask=0b1011, tracks=[track(state=3), track(), EMPTY, track()]))
    assert has(t, lane(1), "dub") and not has(t, lane(1), "stereo") and text(t, lane(1, ".ml-tstate")) == "OVERDUB"
    assert not has(t, lane(2), "rec")


def test_empty_parts_hidden():
    t = face(track=3)
    send_frame(t, frame(mask=0b0011, tracks=[track(), track()]))
    assert shown(t, '.ml-pt[data-part="0"]') and not shown(t, '.ml-pt[data-part="1"]')
    marks = t.evaluate("() => [...document.querySelectorAll('.ml-pt[data-part=\"0\"] .ml-marks s')].map(s => s.className)")
    assert marks == ["f", "f", "", ""], marks
    assert shown(t, ".ml-new") and text(t, ".ml-new") == "+ NEW B · KEEP 1–2 · REC 3", text(t, ".ml-new")
    chg(t, "track", 1)
    assert text(t, ".ml-new") == "+ NEW B · REC 1", text(t, ".ml-new")
    chg(t, "track", 2)
    assert text(t, ".ml-new") == "+ NEW B · KEEP 1 · REC 2", text(t, ".ml-new")
    send_frame(t, frame(mask=0b0011 | 1 << 4, tracks=[track(), track()]))   # B has audio: no + NEW, B's tile shows
    assert not shown(t, ".ml-new") and shown(t, '.ml-pt[data-part="1"]')
    send_frame(t, frame(mask=0))                                            # nothing anywhere
    assert not shown(t, ".ml-new") and shown(t, '.ml-pt[data-part="0"]')


def test_new_part_press():
    t = face(track=2)
    send_frame(t, frame(mask=0b0011, tracks=[track(), track()]))
    click(t, ".ml-new")
    t.wait_for_timeout(250)
    w = writes(t)
    assert [(s, v) for s, v, _ in w] == [("new_part", 1), ("new_part", 0)], w
    assert w[1][2] - w[0][2] >= 89, w[1][2] - w[0][2]
    assert has(t, ".ml-new", "armed") and shown(t, '.ml-pt[data-part="1"]') and has(t, '.ml-pt[data-part="1"]', "queued")
    marks = t.evaluate("() => [...document.querySelectorAll('.ml-pt[data-part=\"1\"] .ml-marks s')].map(s => s.className)")
    assert marks == ["c", "r", "", ""], marks                               # 1 copied, 2 records
    assert "→ B AT LOOP END" in text(t, ".ml-pstate"), text(t, ".ml-pstate")
    send_frame(t, frame(part=1, mask=0b0011 | 0b0011 << 4, tracks=[track(), track(state=1)]))
    assert not has(t, ".ml-new", "armed") and has(t, '.ml-pt[data-part="1"]', "sel")
    assert not has(t, '.ml-pt[data-part="1"]', "queued") and not has(t, '.ml-pt[data-part="0"]', "sel")


def test_part_tile_writes_part():
    t = face()
    send_frame(t, frame(mask=1 | 1 << 4, tracks=[track()]))
    click(t, '.ml-pt[data-part="1"]')
    assert [(s, v) for s, v, _ in writes(t)] == [("part", 1)], writes(t)
    assert has(t, '.ml-pt[data-part="1"]', "queued") and has(t, '.ml-pt[data-part="0"]', "sel")
    send_frame(t, frame(mask=1 | 1 << 4, tracks=[track()]))               # still on A: still waiting
    assert has(t, '.ml-pt[data-part="1"]', "queued")
    send_frame(t, frame(part=1, mask=1 | 1 << 4, tracks=[track()]))
    assert has(t, '.ml-pt[data-part="1"]', "sel") and not has(t, '.ml-pt[data-part="1"]', "queued")
    assert not has(t, '.ml-pt[data-part="0"]', "sel")
    send_frame(t, frame(part=2, mask=1 | 1 << 4 | 1 << 8, tracks=[track()]))   # switched by a footswitch
    assert has(t, '.ml-pt[data-part="2"]', "sel") and not [p for p in "0123" if has(t, '.ml-pt[data-part="%s"]' % p, "queued")]


def test_song_key_toggles():
    t = face()
    click(t, ".ml-song")
    assert [(s, v) for s, v, _ in writes(t)] == [("song", 1)] and has(t, ".ml-song", "lit")
    click(t, ".ml-song")
    assert [(s, v) for s, v, _ in writes(t)][-1] == ("song", 0) and not has(t, ".ml-song", "lit")


def test_two_faces_independent():
    t = face()
    t.evaluate("""() => {
        const h2 = document.createElement('div');
        h2.className = 'pedal-host second';
        h2.innerHTML = document.querySelector('.pedal-host').innerHTML;
        document.body.appendChild(h2);
        window.writes2 = [];
        window.ev2 = o => mlFace(Object.assign({ icon: [h2] }, o), { set_port_value: (s, v) => writes2.push([s, v]) });
        ev2({ type: 'start', ports: [{ symbol: 'track', value: 1 }] });
    }""")
    chg(t, "track", 3)
    chg(t, "volume_1", -12)
    send_frame(t, frame(mask=1, tracks=[track()]))
    second = t.evaluate("""() => { const r = document.querySelector('.second .ml-pedal');
        return [r.querySelector('.ml-lane.sel').dataset.track, r.querySelector('.ml-lane').className,
                r.querySelector('.ml-vol .ml-val').textContent]; }""")
    assert second[0] == "1" and "empty" in second[1].split() and second[2] == "0.0 dB", second
    assert has(t, lane(3), "sel") and not has(t, lane(1), "empty")


# ------------------------------------------------------------------------------------------------ waveforms (Task 6)
# Pixels of lane n's canvas: {x: [(r, g, b, a) per row]}, read from its backing store (device pixels).
PIXELS = """([n, f0, f1]) => {
    const c = document.querySelector('.ml-lane[data-track="' + n + '"] canvas'), g = c.getContext('2d');
    const x0 = Math.floor(f0 * c.width), x1 = Math.max(x0 + 1, Math.floor(f1 * c.width));
    const d = g.getImageData(x0, 0, x1 - x0, c.height).data, cols = [];
    for (let x = 0; x < x1 - x0; x++) {
        const col = [];
        for (let y = 0; y < c.height; y++) { const i = (y * (x1 - x0) + x) * 4; col.push([d[i], d[i + 1], d[i + 2], d[i + 3]]); }
        cols.push(col);
    }
    return { w: c.width, h: c.height, cols };
}"""


def pixels(t, n, f0, f1):
    return t.evaluate(PIXELS, [n, f0, f1])


def pink(p):
    return p[3] > 200 and p[0] > 200 and p[1] < 120 and p[2] > 100


def black(p):
    return p[3] > 200 and max(p[:3]) < 70


def ink(p):
    return p[3] > 40


def playing(t, tr, pos, loop_ms=2000, n=1):
    send_frame(t, frame(mask=1 << (n - 1), loop_ms=loop_ms, tracks=[EMPTY] * (n - 1) + [tr]))
    chg(t, "pos_%d" % n, pos)


def test_played_audio_is_pink():
    t = face()
    playing(t, track(level=200), .5)
    behind, ahead = pixels(t, 1, .24, .26), pixels(t, 1, .74, .76)
    assert any(pink(p) for col in behind["cols"] for p in col), "no pink behind the playhead"
    assert not any(pink(p) for col in ahead["cols"] for p in col), "pink ahead of the playhead"
    assert any(black(p) for col in ahead["cols"] for p in col), "no black bars ahead of the playhead"
    head = pixels(t, 1, .495, .505)                          # the playhead: a black line top to bottom
    assert any(all(black(p) or pink(p) for p in col[8:]) for col in head["cols"]), "no playhead at 50 %"


def test_stereo_draws_two_sides():
    t = face()
    tr = track(stereo=1)
    tr["L"], tr["R"] = [255] * 64, [25] * 64
    playing(t, tr, .9)
    px = pixels(t, 1, .3, .4)
    mid = px["h"] // 2
    up = max(sum(ink(p) for p in col[:mid - 1]) for col in px["cols"])
    down = max(sum(ink(p) for p in col[mid + 1:]) for col in px["cols"])
    assert up > 2 * down > 0, (up, down)
    assert has(t, lane(1), "stereo") and shown(t, lane(1, ".ml-lr-l"))


def test_recording_draws_behind_playhead():
    t = face()
    playing(t, track(state=1, n=26, level=150), .4)
    assert has(t, lane(1), "rec")
    px = pixels(t, 1, .45, 1)
    mid = px["h"] // 2
    stray = [x for x, col in enumerate(px["cols"]) for y, p in enumerate(col) if ink(p) and abs(y - mid) > 1]
    assert not stray, "ink right of 45 %%: %d pixels" % len(stray)
    assert any(pink(p) for col in pixels(t, 1, .2, .3)["cols"] for p in col)


def test_long_take_squeezes_at_loop_end():
    t = face()
    playing(t, track(state=1, loops=2, n=77, level=100), 1.2)
    px = pixels(t, 1, .495, .505)
    assert any(ink(col[3]) and not pink(col[3]) for col in px["cols"]), "no loop boundary at 50 %"
    assert not any(ink(col[3]) for col in pixels(t, 1, .2, .3)["cols"]), "a boundary where none belongs"


def test_overdub_ticks():
    t = face()
    playing(t, track(level=100), .5)
    send_frame(t, frame(mask=1, tracks=[track(state=3, level=200)]))
    assert has(t, lane(1), "dub") and text(t, lane(1, ".ml-stamp")) == "DUB · LAYER 2"
    px = pixels(t, 1, .2, .3)
    mid, s = px["h"] / 2, px["h"] / 2 - 4
    old = round(mid - 100 / 255 * s)
    assert any(black(col[y]) for col in px["cols"] for y in range(old - 2, old + 2)), "no tick at the old height"
    ahead = pixels(t, 1, .7, .8)
    assert not any(black(col[y]) and pink(col[y + 3]) for col in ahead["cols"] for y in range(old - 2, old + 2))


def test_first_take_fills_lane():
    t = face()
    playing(t, track(state=1, loops=0, bpl=0, n=15, level=150), 1.5)
    for f in (.01, .5, .97):
        assert any(pink(p) for col in pixels(t, 1, f, f + .02)["cols"] for p in col), f
    assert text(t, lane(1, ".ml-meta")) == "RECORDING · 1.5 S"


def test_meta_text():
    t = face()
    playing(t, track(loops=2, layers=1, n=128), .3, loop_ms=3000)
    assert text(t, lane(1, ".ml-meta")) == "6.0 s · ×2 · 1 LAYER"
    playing(t, track(state=1, loops=2, n=90), 1.4)
    assert text(t, lane(1, ".ml-meta")) == "RECORDING · 1.4 LOOPS"


def test_readout_follows_selected_track():
    t = face(track=2)
    send_frame(t, frame(mask=3, loop_ms=2000, tracks=[track(), track(loops=2, n=128)]))
    chg(t, "pos_1", .9)
    chg(t, "pos_2", 1.25)
    assert text(t, ".ml-ro-time") == "0:00.5" and text(t, ".ml-ro-pass") == "PASS 2", (text(t, ".ml-ro-time"), text(t, ".ml-ro-pass"))
    chg(t, "track", 1)
    assert text(t, ".ml-ro-time") == "0:01.8" and text(t, ".ml-ro-pass") == "PASS 1"


def test_canvas_follows_device_pixels():
    t = face()
    playing(t, track(), .5)
    w, cw = t.evaluate("() => { const c = document.querySelector('.ml-lane canvas'); return [c.width, c.clientWidth]; }")
    assert w == cw, (w, cw)                                    # dpr 1 here: one backing pixel per CSS pixel


if __name__ == "__main__":
    from playwright.sync_api import sync_playwright
    failed = 0
    with sync_playwright() as p:
        BROWSER = rs.launch(p)
        for name, fn in list(globals().items()):
            if name.startswith("test_"):
                try:
                    fn()
                    print("ok  ", name)
                except Exception as e:  # an assertion, or the script throwing in the page
                    failed += 1
                    print("FAIL", name, type(e).__name__, str(e)[:300])
        BROWSER.close()
    sys.exit(1 if failed else 0)
