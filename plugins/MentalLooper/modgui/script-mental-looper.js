/*
 * Mental Looper — the MOD face's script (the studio face). Design: docs/superpowers/specs/2026-12-02-studio-face-design.md.
 *
 * It animates nothing itself: blinks and the head's movements are CSS (stylesheet-mental-looper.css). It only
 *   - follows ports and outputs: state classes on the root (ml-st-0..5 from `looper`, ml-off when bypassed, ml-rec-on
 *     while `rec` is on), the eyes' angle (one turn per loop, from progress x progress_loops), the readout, the keys'
 *     labels, the selected track, each lane's ON / VOL / PAN, the parts bar;
 *   - follows the plugin's #face frames (hmi/FaceFrame.hpp, a patch:Set mod-ui hands over as {type: 'change', uri,
 *     value}): which parts and tracks hold audio, each track's state and bars;
 *   - writes ports through funcs.set_port_value: the keys (1 while held, at least 90 ms: MOD reads control ports once
 *     per audio block, so a shorter 1 can be missed), REC/DUB and + NEW (fixed 90 ms presses: a hold on B undoes, a
 *     click here must not), a lane click (track), ON (on_n), the VOL / PAN strips (volume_n / pan_n), parts and Song.
 * mod-ui sends no change event for a value this script writes, so each write is applied here too.
 * Native DOM only (event.icon[0]), with the state kept on the root: tests/test_modgui_face.py drives this script.
 */
function (event, funcs) {
    var MIN_HOLD = 90;  // ms
    var KEYS = ['stop_play', 'undo', 'redo', 'clear_track', 'clear_all'];
    var PN = 'ABCD', WORD = ['EMPTY', 'RECORDING', 'PLAYING', 'OVERDUB'], LOOP = 4;

    var host = event.icon && event.icon[0];
    if (!host) return;
    var root = host.matches('[class*="ml-pedal"]') ? host : host.querySelector('[class*="ml-pedal"]');
    if (!root) return;
    function q(s) { return root.querySelector(s); }
    function qa(s) { return Array.prototype.slice.call(root.querySelectorAll(s)); }
    function clamp(v, a, b) { return Math.max(a, Math.min(b, v)); }
    function lane(t) { return q('.ml-lane[data-track="' + (t + 1) + '"]'); }

    if (event.type === 'start') {
        var st = root._ml = { funcs: funcs, port: {}, held: {}, steps: [], looper: 0, progress: 0, loops: 1, songStep: 0,
                              takeSecs: 0, part: 0, queued: -1, armed: -1, sel: 1, on: [1, 1, 1, 1], vol: [0, 0, 0, 0],
                              pan: [0, 0, 0, 0], pos: [0, 0, 0, 0], frame: null, dubFrom: [null, null, null, null],
                              view: 'tracks', edit: 0 };
        for (var i = 0; i < 16; i++) st.steps.push([i ? LOOP : 0, 1]);
        wire(st);
        if (q('.mod-light.off')) root.classList.add('ml-off');
        (event.ports || []).forEach(function (p) { apply(st, p.symbol, p.value); });
        parts(st);
        for (var t = 0; t < 4; t++) drawLane(st, t);
        return;
    }
    if (event.type !== 'change' || !root._ml) return;
    if (event.uri && /#face$/.test(event.uri)) frameIn(root._ml, parseFrame(event.value));
    else if (event.symbol) apply(root._ml, event.symbol, event.value);

    // ----------------------------------------------------------------------------------------------------- follow
    function apply(st, sym, v) {
        var m;
        if (sym === ':bypass') root.classList.toggle('ml-off', v > 0.5);
        else if (sym === 'looper') { st.looper = Math.round(v); state(st); }
        else if (sym === 'progress') { st.progress = v; eyes(st); readout(st); }
        else if (sym === 'progress_loops') { st.loops = Math.max(1, Math.round(v)); eyes(st); readout(st); }
        else if (sym === 'take_secs') { st.takeSecs = Math.max(0, v); readout(st); }
        else if (sym === 'song_step') st.songStep = Math.round(v);
        else if (sym === 'track') {
            st.sel = clamp(Math.round(v), 1, 4);
            qa('.ml-lane').forEach(function (l) { l.classList.toggle('sel', +l.getAttribute('data-track') === st.sel); });
            q('.ml-rec').textContent = 'REC / DUB · ' + st.sel;
            parts(st);
        }
        else if ((m = /^on_([1-4])$/.exec(sym))) { st.on[m[1] - 1] = v > 0.5 ? 1 : 0; drawLane(st, m[1] - 1); }
        else if ((m = /^volume_([1-4])$/.exec(sym))) { st.vol[m[1] - 1] = Math.round(v * 2) / 2; strips(st, m[1] - 1); }
        else if ((m = /^pan_([1-4])$/.exec(sym))) { st.pan[m[1] - 1] = Math.round(v); strips(st, m[1] - 1); }
        else if ((m = /^pos_([1-4])$/.exec(sym))) { st.pos[m[1] - 1] = Math.max(0, v); drawLane(st, m[1] - 1); }
        else if (sym === 'part') { st.part = clamp(Math.round(v), 0, 3); parts(st); }
        else if (sym === 'song') { st.port.song = v > 0.5; q('.ml-song').classList.toggle('lit', st.port.song); }
        else if (sym === 'rec') { st.port.rec = v > 0.5; root.classList.toggle('ml-rec-on', st.port.rec); }
        else if (sym === 'new_part') st.port.new_part = v > 0.5;
        else if (sym === 'stop_clear') { st.port.stop_clear = v > 0.5; paintKey(st, 'stop_play'); }
        else if (KEYS.indexOf(sym) >= 0) { st.port[sym] = v > 0.5; paintKey(st, sym); }
        else if ((m = /^step(\d+)_(part|repeats)$/.exec(sym))) {
            var j = +m[1] - 1;
            if (j >= 0 && j < 16) st.steps[j][m[2] === 'part' ? 0 : 1] = Math.round(v);
        }
    }

    // looper: 0 nothing recorded, 1 stopped, 2 playing, 3 writing, 4 first take, 5 waiting, 6 stopping (an End of
    // loop or Fade stop runs: the head plays on, STOP blinks).
    function running(st) { return st.looper === 2 || st.looper === 3 || st.looper === 5 || st.looper === 6; }
    function state(st) {
        var k = st.looper === 6 ? 2 : st.looper;
        for (var n = 0; n <= 5; n++) root.classList.toggle('ml-st-' + n, k === n);
        var key = q('.ml-key[data-port="stop_play"]');
        q('.ml-key-label').textContent = st.looper >= 2 ? '■ STOP' : '▶ PLAY';
        key.classList.toggle('ml-stopping', st.looper === 6);
        q('.ml-rec').classList.toggle('live', st.looper === 3 || st.looper === 4);
        eyes(st);
        readout(st);
        parts(st);
    }

    // One turn per loop while the loop runs (playing, writing, waiting, stopping); otherwise the eyes keep their angle:
    // the engine jumps back to 0 when it stops. An exact 0 is that stop (mod-host can deliver it before looper = 1, and
    // an arm while stopped is waiting too): hold. The first take spins in CSS.
    function eyes(st) {
        if (!running(st) || st.progress === 0) return;
        var x = st.progress * st.loops, a = (x - Math.floor(x)) * 360;
        qa('.ml-spin').forEach(function (g) {
            g.setAttribute('transform', 'rotate(' + ((a * +g.getAttribute('data-spd')) % 360).toFixed(1) + ')');
        });
    }

    function clock(s) {                                  // m:ss.s
        var d = Math.floor(Math.max(0, s) * 10 + 1e-6), r = d % 600;
        return Math.floor(d / 600) + ':' + (r < 100 ? '0' : '') + Math.floor(r / 10) + '.' + r % 10;
    }
    // The selected track's place in the loop and which of its loops plays; the first take shows its time.
    function readout(st) {
        var first = st.looper === 4, x = st.progress * st.loops, pass = Math.min(Math.floor(x), st.loops - 1);
        var loopMs = st.frame ? st.frame.loopMs : 0;
        q('.ml-ro-lbl').textContent = first ? 'TAKE' : 'LOOP';
        q('.ml-ro-time').textContent = clock(first ? st.takeSecs : (x - Math.floor(x)) * loopMs / 1000);
        q('.ml-ro-pass').textContent = first ? 'NEW LOOP' : 'PASS ' + (pass + 1);
    }

    function paintKey(st, sym) {
        var on = !!(st.held[sym] || st.port[sym] || (sym === 'stop_play' && st.port.stop_clear));
        var el = q('.ml-key[data-port="' + sym + '"]');
        if (el) el.classList.toggle('on', on);
    }

    function strips(st, t) {
        var l = lane(t), db = st.vol[t], p = st.pan[t];
        var vf = l.querySelector('.ml-vol .ml-fill'), pf = l.querySelector('.ml-pan .ml-fill');
        vf.style.left = '0';
        vf.style.width = ((db + 60) / 66 * 100).toFixed(2) + '%';
        l.querySelector('.ml-vol .ml-val').textContent = (db > 0 ? '+' : db < 0 ? '−' : '') + Math.abs(db).toFixed(1) + ' dB';
        pf.style.left = (50 + Math.min(0, p) / 2) + '%';
        pf.style.width = Math.abs(p) / 2 + '%';
        l.querySelector('.ml-pan .ml-val').textContent = !p ? 'C' : (p < 0 ? 'L' : 'R') + Math.abs(p);
    }

    // ------------------------------------------------------------------------------------------------- the frame
    // [version, part, mask, loop ms], then per track [state, stereo, layers, loops, bpl, n], n left bars, n right bars
    // if stereo. Anything else (a newer plugin's frame) is dropped.
    function parseFrame(v) {
        if (!v || v[0] !== 1 || v.length < 4) return null;
        var f = { part: v[1], mask: v[2], loopMs: v[3], tracks: [] }, i = 4;
        for (var t = 0; t < 4; t++) {
            var h = v.slice(i, i + 6), n = h[5] || 0;
            if (h.length < 6 || i + 6 + n * (h[1] ? 2 : 1) > v.length) return null;
            i += 6;
            var L = v.slice(i, i + n);
            i += n;
            var R = h[1] ? v.slice(i, i + n) : null;
            if (h[1]) i += n;
            f.tracks.push({ state: h[0], stereo: !!h[1], layers: h[2], loops: h[3], bpl: h[4], L: L, R: R });
        }
        return f;
    }

    function frameIn(st, f) {
        if (!f) return;
        if (!st.frame || f.part !== st.frame.part) { st.part = f.part; st.armed = -1; }   // a switch happened
        st.frame = f;
        parts(st);
        readout(st);
        for (var t = 0; t < 4; t++) drawLane(st, t);
    }

    function bits(st, p) { return st.frame ? (st.frame.mask >> (p * 4)) & 15 : 0; }

    // Tiles for parts with audio, the current and a queued one; + NEW while the next part is empty and this one is not.
    function parts(st) {
        var cur = st.frame ? st.frame.part : st.part, next = (cur + 1) % 4, sel = st.sel - 1, keep = [];
        for (var t = 0; t < sel; t++) if (bits(st, cur) >> t & 1) keep.push(t + 1);
        st.queued = st.armed >= 0 ? st.armed : st.part !== cur ? st.part : -1;
        qa('.ml-pt').forEach(function (b) {
            var p = +b.getAttribute('data-part'), has = bits(st, p);
            b.hidden = !has && p !== cur && p !== st.queued;
            b.classList.toggle('sel', p === cur);
            b.classList.toggle('queued', p === st.queued);
            b.querySelectorAll('.ml-marks s').forEach(function (s, k) {
                s.className = p === st.armed ? (keep.indexOf(k + 1) >= 0 ? 'c' : k === sel ? 'r' : '')
                                             : has >> k & 1 ? 'f' : '';
            });
        });
        var nb = q('.ml-new'), contiguous = keep.length && keep[keep.length - 1] - keep[0] === keep.length - 1;
        nb.hidden = st.armed < 0 && (bits(st, next) !== 0 || bits(st, cur) === 0);
        nb.classList.toggle('armed', st.armed >= 0);
        nb.innerHTML = '+ NEW <b>' + PN[next] + '</b>' + (keep.length ? ' · KEEP ' + (keep.length > 1 && contiguous
                       ? keep[0] + '–' + keep[keep.length - 1] : keep.join(', ')) : '') + ' · REC ' + st.sel;
        q('.ml-pstate').innerHTML = (running(st) ? 'PLAYING' : 'PART') + ' <em>' + PN[cur] + '</em>'
            + (st.queued >= 0 ? ' → <em>' + PN[st.queued] + '</em> AT LOOP END' : '');
    }

    // Lane t's state word, classes and meta line from the frame. The waveform is drawn in Task 6.
    function drawLane(st, t) {
        var l = lane(t), tr = st.frame ? st.frame.tracks[t] : null, s = tr ? tr.state : 0, off = !st.on[t];
        l.classList.toggle('empty', !s);
        l.classList.toggle('rec', s === 1);
        l.classList.toggle('dub', s === 3);
        l.classList.toggle('off', off);
        l.classList.toggle('stereo', !!(s && tr.stereo));
        l.querySelector('.ml-tstate').textContent = off ? 'OFF' : WORD[s] || 'EMPTY';
        l.querySelector('.ml-on').textContent = off ? 'OFF' : 'ON';
        var meta = '';
        if (s === 1) meta = 'RECORDING · ' + st.pos[t].toFixed(1) + (tr.bpl ? ' LOOPS' : ' S');
        else if (s) meta = (st.frame.loopMs * tr.loops / 1000).toFixed(1) + ' s · ×' + tr.loops
                           + (tr.layers ? ' · ' + tr.layers + (tr.layers > 1 ? ' LAYERS' : ' LAYER') : '');
        l.querySelector('.ml-meta').textContent = meta;
    }

    // ------------------------------------------------------------------------------------------------------ write
    function wire(st) {
        function send(sym, v) {
            apply(st, sym, v);
            st.funcs.set_port_value(sym, v);
        }
        function press(sym) {                            // a fixed press, whatever the pointer does
            send(sym, 1);
            setTimeout(function () { send(sym, 0); }, MIN_HOLD);
        }

        KEYS.forEach(function (sym) {
            var el = q('.ml-key[data-port="' + sym + '"]'), downAt = 0, down = false;
            function release() {
                if (!down) return;
                down = false;
                st.held[sym] = false;
                paintKey(st, sym);
                var held = Date.now() - downAt;
                if (held < MIN_HOLD) setTimeout(function () { send(sym, 0); }, MIN_HOLD - held);
                else send(sym, 0);
            }
            el.addEventListener('pointerdown', function (e) {
                e.preventDefault();
                downAt = Date.now();
                down = true;
                st.held[sym] = true;
                send(sym, 1);
            });
            ['pointerup', 'pointerleave', 'pointercancel'].forEach(function (t) { el.addEventListener(t, release); });
        });

        var recBusy = false;
        q('.ml-rec').addEventListener('pointerdown', function (e) {
            e.preventDefault();
            if (recBusy) return;
            recBusy = true;
            press('rec');
            setTimeout(function () { recBusy = false; }, MIN_HOLD);
        });

        qa('.ml-lane').forEach(function (l) {
            var t = +l.getAttribute('data-track') - 1;
            l.addEventListener('click', function (e) {
                if (!e.target.closest('.ml-on, .ml-mix')) send('track', t + 1);
            });
            l.querySelector('.ml-on').addEventListener('click', function () { send('on_' + (t + 1), st.on[t] ? 0 : 1); });
            // VOL / PAN: drag sideways (1 px = 0.5 dB / 1 pan step), double-click for 0.
            [['volume', '.ml-vol', 0.5, -60, 6, st.vol], ['pan', '.ml-pan', 1, -100, 100, st.pan]].forEach(function (d) {
                var el = l.querySelector(d[1]), sym = d[0] + '_' + (t + 1), drag = null;
                el.addEventListener('pointerdown', function (e) {
                    e.preventDefault();
                    drag = { x0: e.clientX, v0: d[5][t] };
                    if (el.setPointerCapture) el.setPointerCapture(e.pointerId);
                });
                el.addEventListener('pointermove', function (e) {
                    if (!drag) return;
                    var v = clamp(Math.round((drag.v0 + (e.clientX - drag.x0) * d[2]) / d[2]) * d[2], d[3], d[4]);
                    if (v !== d[5][t]) send(sym, v);
                });
                ['pointerup', 'pointercancel'].forEach(function (n) { el.addEventListener(n, function () { drag = null; }); });
                el.addEventListener('dblclick', function () { send(sym, 0); });
            });
        });

        qa('.ml-pt').forEach(function (b) {
            b.addEventListener('click', function () { st.armed = -1; send('part', +b.getAttribute('data-part')); });
        });
        // + NEW: footswitch B's double-tap (Looper::newPart on the selected track). Clicked again it cancels: back to
        // the current part.
        q('.ml-new').addEventListener('click', function () {
            var cur = st.frame ? st.frame.part : st.part;
            if (st.armed >= 0) { st.armed = -1; send('part', cur); return; }
            st.armed = (cur + 1) % 4;
            parts(st);
            press('new_part');
        });
        q('.ml-song').addEventListener('click', function () { send('song', st.port.song ? 0 : 1); });
    }
}
