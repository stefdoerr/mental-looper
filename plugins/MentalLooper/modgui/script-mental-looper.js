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
 *     click here must not), a lane click (track), ON (on_n), the VOL / PAN strips (volume_n / pan_n), parts and Song,
 *     and the song arranger's edits (the hidden stepN_part / stepN_repeats ports; the edited step is the face's own).
 * mod-ui sends no change event for a value this script writes, so each write is applied here too.
 * Native DOM only (event.icon[0]), with the state kept on the root: tests/test_modgui_face.py drives this script.
 */
function (event, funcs) {
    var MIN_HOLD = 90;  // ms
    var KEYS = ['stop_play', 'undo', 'redo', 'clear_track', 'clear_all'];
    var PN = 'ABCD', WORD = ['EMPTY', 'RECORDING', 'PLAYING', 'OVERDUB'], LOOP = 4, STOP = 5;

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
                              view: 'tracks', edit: 0, pass: 0, partLoops: [1, 1, 1, 1] };
        for (var i = 0; i < 16; i++) st.steps.push([i ? LOOP : 0, 1]);
        wire(st);
        if (q('.mod-light.off')) root.classList.add('ml-off');
        (event.ports || []).forEach(function (p) { apply(st, p.symbol, p.value); });
        parts(st);
        for (var t = 0; t < 4; t++) drawLane(st, t);
        drawSong(st);
        return;
    }
    if (event.type !== 'change' || !root._ml) return;
    if (event.uri && /#face$/.test(event.uri)) frameIn(root._ml, parseFrame(event.value));
    else if (event.symbol) apply(root._ml, event.symbol, event.value);

    // ----------------------------------------------------------------------------------------------------- follow
    function apply(st, sym, v) {
        var m;
        if (sym === ':bypass') { root.classList.toggle('ml-off', v > 0.5); for (var b = 0; b < 4; b++) drawLane(st, b); }
        else if (sym === 'looper') {
            var was = st.looper === 1;
            st.looper = Math.round(v);
            state(st);
            if (was !== (st.looper === 1)) for (var c = 0; c < 4; c++) drawLane(st, c);   // STOPPED comes and goes
        }
        else if (sym === 'progress') { st.progress = v; eyes(st); }
        else if (sym === 'progress_loops') { st.loops = Math.max(1, Math.round(v)); eyes(st); }
        else if (sym === 'take_secs') { st.takeSecs = Math.max(0, v); readout(st); }
        else if (sym === 'song_step') { st.songStep = Math.round(v); drawSong(st); }
        else if (sym === 'track') {
            st.sel = clamp(Math.round(v), 1, 4);
            qa('.ml-lane').forEach(function (l) { l.classList.toggle('sel', +l.getAttribute('data-track') === st.sel); });
            q('.ml-rec').textContent = 'REC / DUB · ' + st.sel;
            parts(st);
            readout(st);
        }
        else if ((m = /^on_([1-4])$/.exec(sym))) { st.on[m[1] - 1] = v > 0.5 ? 1 : 0; drawLane(st, m[1] - 1); }
        else if ((m = /^volume_([1-4])$/.exec(sym))) { st.vol[m[1] - 1] = Math.round(v * 2) / 2; strips(st, m[1] - 1); }
        else if ((m = /^pan_([1-4])$/.exec(sym))) { st.pan[m[1] - 1] = Math.round(v); strips(st, m[1] - 1); }
        else if ((m = /^pos_([1-4])$/.exec(sym))) {
            st.pos[m[1] - 1] = Math.max(0, v);
            drawLane(st, m[1] - 1);
            if (+m[1] === st.sel) { readout(st); pip(st); }
        }
        else if (sym === 'part') {
            // The plugin writes the part to play next back to this port: once it has shown the armed new part, any
            // other value means the engine dropped it (REC, STOP, Clear All, Song on, a load) or the knob moved.
            st.part = clamp(Math.round(v), 0, 3);
            if (st.armed >= 0 && st.part === st.armed) st.armedSeen = true;
            else if (st.armed >= 0 && st.armedSeen) st.armed = -1;
            parts(st);
        }
        else if (sym === 'song') { st.port.song = v > 0.5; q('.ml-song').classList.toggle('lit', st.port.song); drawSong(st); }
        else if (sym === 'rec') { st.port.rec = v > 0.5; root.classList.toggle('ml-rec-on', st.port.rec); }
        else if (sym === 'new_part') st.port.new_part = v > 0.5;
        else if (sym === 'stop_clear') { st.port.stop_clear = v > 0.5; paintKey(st, 'stop_play'); }
        else if (KEYS.indexOf(sym) >= 0) { st.port[sym] = v > 0.5; paintKey(st, sym); }
        else if ((m = /^step(\d+)_(part|repeats)$/.exec(sym))) {
            var j = +m[1] - 1;
            if (j >= 0 && j < 16) { st.steps[j][m[2] === 'part' ? 0 : 1] = Math.round(v); drawSong(st); }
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
        drawSong(st);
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
    // The selected track's place in its loop (pos_n: loops into the track) and which of its loops plays; the first
    // take (pos_n: seconds) shows its time.
    function readout(st) {
        var first = st.looper === 4, x = st.pos[st.sel - 1], loopMs = st.frame ? st.frame.loopMs : 0;
        q('.ml-ro-lbl').textContent = first ? 'TAKE' : 'LOOP';
        q('.ml-ro-time').textContent = clock(first ? st.takeSecs : (x - Math.floor(x)) * loopMs / 1000);
        q('.ml-ro-pass').textContent = first ? 'NEW LOOP' : 'PASS ' + (Math.floor(x) + 1);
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
        f.pass = v[i] || 0;                              // the song's pass: passes of the playing step done
        return f;
    }

    function frameIn(st, f) {
        if (!f) return;
        var prev = st.frame;
        if (!prev || f.part !== prev.part) { st.part = f.part; st.armed = -1; }   // a switch happened
        for (var k = 0; k < 4; k++) {                    // an overdub starts: keep the bars it started from
            var a = prev && prev.part === f.part ? prev.tracks[k] : null;
            if (f.tracks[k].state !== 3) st.dubFrom[k] = null;
            else if (!st.dubFrom[k] && a && a.state !== 3 && a.L.length) st.dubFrom[k] = a;
        }
        st.frame = f;
        var loops = 1;                                   // the part's pass, in loops: its longest track
        f.tracks.forEach(function (tr) { if (tr.state) loops = Math.max(loops, tr.loops); });
        st.partLoops[f.part] = loops;
        st.pass = f.pass;
        parts(st);
        readout(st);
        for (var t = 0; t < 4; t++) drawLane(st, t);
        drawSong(st);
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

    // Lane t from the frame and pos_n: state word, classes, meta line and the waveform. Bars span the whole track
    // (playing, overdubbing: its loops), the take so far within the loops it has reached (recording onto the loop), or
    // the whole width (the first take). Pink behind the playhead, black ahead; a thin line per loop boundary.
    function drawLane(st, t) {
        var l = lane(t), tr = st.frame ? st.frame.tracks[t] : null, s = tr ? tr.state : 0, off = !st.on[t];
        var stopped = s === 2 && !off && st.looper === 1;   // the looper stopped: nothing plays
        l.classList.toggle('empty', !s);
        l.classList.toggle('rec', s === 1);
        l.classList.toggle('dub', s === 3);
        l.classList.toggle('off', off);
        l.classList.toggle('stopped', stopped);
        l.classList.toggle('stereo', !!(s && tr.stereo));
        l.querySelector('.ml-tstate').textContent = off ? 'OFF' : stopped ? 'STOPPED' : WORD[s] || 'EMPTY';
        l.querySelector('.ml-on').textContent = off ? 'OFF' : 'ON';
        var meta = '';
        if (s === 1) meta = 'RECORDING · ' + st.pos[t].toFixed(1) + (tr.bpl ? ' LOOPS' : ' S');
        else if (s) meta = (st.frame.loopMs * tr.loops / 1000).toFixed(1) + ' s · ×' + tr.loops
                           + (tr.layers ? ' · ' + tr.layers + (tr.layers > 1 ? ' LAYERS' : ' LAYER') : '');
        l.querySelector('.ml-meta').textContent = meta;
        l.querySelector('.ml-stamp').textContent = s === 3 ? 'DUB · LAYER ' + tr.layers : 'REC';
        paint(st, t, l.querySelector('canvas'), s ? tr : null);
    }

    function paint(st, t, c, tr) {
        var dpr = window.devicePixelRatio || 1, w = c.clientWidth, h = c.clientHeight;
        if (c.width !== Math.round(w * dpr) || c.height !== Math.round(h * dpr)) {
            c.width = Math.round(w * dpr);
            c.height = Math.round(h * dpr);
        }
        var g = c.getContext('2d');
        g.setTransform(dpr, 0, 0, dpr, 0, 0);
        g.clearRect(0, 0, w, h);
        if (!tr || !w) return;
        var n = tr.L.length, pos = st.pos[t], mid = h / 2, s = h / 2 - 4, first = !tr.bpl, rec = tr.state === 1;
        var lpb = tr.bpl > 0 ? 1 / tr.bpl : -tr.bpl;                    // loops per bar
        var span = first ? Math.max(n, 1) : rec ? Math.max(1, Math.ceil(pos - 1e-9)) : Math.max(1, tr.loops);
        var unit = first ? 1 : lpb;                                      // a bar's length in span units
        var head = first ? span : Math.min(pos, span);                  // the playhead in span units
        var old = tr.state === 3 ? st.dubFrom[t] : null;
        g.fillStyle = 'rgba(0,0,0,.25)';
        if (!first) for (var k = 1; k < span; k++) g.fillRect(Math.round(w * k / span), 0, 1, h);
        // A bar per column group: when there are more bars than pixels, each column shows the loudest under it.
        var bw = unit / span * w, step = bw >= 1 ? 1 : Math.ceil(1 / bw);
        for (var b = 0; b < n; b += step) {
            var e = Math.min(n, b + step), top = 0, bot = 0, was = -1;
            for (var j = b; j < e; j++) {
                top = Math.max(top, tr.L[j]);
                bot = Math.max(bot, tr.R ? tr.R[j] : tr.L[j]);
                if (old && j < old.L.length) was = Math.max(was, old.L[j]);
            }
            var played = (b + (e - b) / 2) * unit < head;
            if (rec && !played) continue;                                // a new take draws in as it is recorded
            var x = b * bw, wid = Math.max(.8, (e - b) * bw - (bw >= 2 ? 1 : 0));
            g.fillStyle = played ? '#ff3d8b' : '#111';
            g.fillRect(x, mid - top / 255 * s, wid, top / 255 * s);
            g.fillRect(x, mid, wid, bot / 255 * s);
            if (played && was >= 0 && was !== top) {                     // where the layer under the dub peaked
                g.fillStyle = '#111';
                g.fillRect(x, mid - was / 255 * s - 1, wid, 2);
                g.fillRect(x, mid + was / 255 * s - 1, wid, 2);
            }
        }
        g.fillStyle = '#111';
        g.fillRect(0, mid - .5, w, 1);
        var px = Math.min(w - 1.5, Math.max(1.5, head / span * w));
        g.fillRect(px - 1.5, 0, 3, h);
        g.beginPath();
        g.moveTo(px - 6, 0);
        g.lineTo(px + 6, 0);
        g.lineTo(px, 7);
        g.closePath();
        g.fillStyle = '#ff3d8b';
        g.fill();
        g.strokeStyle = '#111';
        g.lineWidth = 1.5;
        g.stroke();
    }

    // ------------------------------------------------------------------------------------------------- the song
    // 16 steps up to the first Loop or Stop; the playing step (song on) is pink with a bar per repeat: done ones full,
    // the current filling with the selected track's place in its loop, later ones empty.
    function songEnd(st) { for (var j = 0; j < 16; j++) if (st.steps[j][0] >= LOOP) return j; return 16; }
    function playingStep(st) { return st.port.song && st.songStep > 0 ? st.songStep - 1 : -1; }
    function locked(st) {                                // INSERT / DELETE at or before the playing step
        var now = playingStep(st);
        return now >= 0 && st.looper >= 2 && st.looper <= 6 && st.edit <= now;
    }
    function drawSong(st) {
        var end = songEnd(st), now = playingStep(st);
        qa('.ml-cell').forEach(function (c) {
            var j = +c.getAttribute('data-step') - 1, p = clamp(st.steps[j][0], 0, STOP), r = st.steps[j][1];
            var h = '<span class="ml-n">' + (j + 1) + '</span>';
            if (j > end) { /* after the end: its number only */ }
            else if (p >= LOOP) h += '<span class="ml-L">' + (p === LOOP ? '↺' : '■') + '</span><span class="ml-r">'
                                     + (p === LOOP ? 'LOOP TO 1' : 'STOP') + '</span>';
            else {
                h += '<span class="ml-L">' + PN[p] + '</span><span class="ml-r">×' + r + '</span><span class="ml-mini">';
                for (var t = 0; t < 4; t++) h += '<s class="' + (bits(st, p) >> t & 1 ? 'f' : '') + '"></s>';
                h += '</span><span class="ml-pips">';
                for (var k = 0; k < r; k++) h += '<s class="' + (j !== now ? '' : k < st.pass ? 'done' : k === st.pass ? 'cur' : '') + '"></s>';
                h += '</span>';
            }
            c.innerHTML = h;
            c.className = 'ml-cell' + (p >= LOOP || j > end ? ' end' : '') + (j > end ? ' dead' : '')
                        + (j === now ? ' now' : '') + (j === st.edit ? ' edit' : '');
        });
        pip(st);
        var e = st.steps[st.edit], part = clamp(e[0], 0, STOP);
        q('.ml-ed-title').textContent = 'STEP ' + (st.edit + 1);
        qa('.ml-seg button').forEach(function (b) { b.classList.toggle('sel', +b.getAttribute('data-part') === part); });
        q('.ml-rep-val').textContent = part < LOOP ? '×' + e[1] : '—';
        q('.ml-ins').disabled = q('.ml-del').disabled = locked(st);
        q('.ml-songsw button').classList.toggle('on', !!st.port.song);
        var passes = 0, secs = 0, loopMs = st.frame ? st.frame.loopMs : 0;
        for (var j = 0; j < end; j++) { passes += st.steps[j][1]; secs += st.steps[j][1] * st.partLoops[st.steps[j][0]] * loopMs / 1000; }
        var n = now >= 0 ? st.steps[now] : null;
        q('.ml-foot').innerHTML = '<span>' + (n ? 'PLAYING STEP <em>' + (now + 1) + '</em> · PART <em>' + PN[clamp(n[0], 0, 3)]
            + '</em> · PASS ' + (st.pass + 1) + ' OF ' + n[1] : st.port.song ? 'SONG MODE ON · STARTS AT THE NEXT PART END'
            : 'SONG MODE OFF · PARTS SWITCH BY HAND') + '</span> <span>SONG: ' + passes + (passes === 1 ? ' PASS' : ' PASSES')
            + (loopMs ? ' ≈ ' + Math.round(secs) + ' S' : '') + ' · THEN '
            + (end < 16 && st.steps[end][0] === STOP ? 'STOPS' : 'LOOPS') + '</span>';
    }
    function pip(st) {
        var cur = q('.ml-cell.now .ml-pips s.cur'), x = st.pos[st.sel - 1];
        if (cur) cur.style.setProperty('--f', (x - Math.floor(x)).toFixed(3));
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
                if (e.button) return;                    // a right-click opens a menu, it is not a press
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
            if (e.button) return;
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
                    if (e.button) return;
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
            st.armedSeen = false;
            parts(st);
            press('new_part');
        });
        q('.ml-song').addEventListener('click', function () { send('song', st.port.song ? 0 : 1); });

        // The views, and the song arranger: a cell picks the step to edit; the panel writes its ports.
        qa('.ml-tabs button').forEach(function (b) {
            b.addEventListener('click', function () {
                st.view = root.dataset.view = b.getAttribute('data-view');
                qa('.ml-tabs button').forEach(function (x) { x.classList.toggle('sel', x === b); });
            });
        });
        qa('.ml-cell').forEach(function (c) {
            c.addEventListener('click', function () { st.edit = +c.getAttribute('data-step') - 1; drawSong(st); });
        });
        function writeSteps(steps) {                     // only the ports that change
            for (var j = 0; j < 16; j++) {
                if (steps[j][0] !== st.steps[j][0]) send('step' + (j + 1) + '_part', steps[j][0]);
                if (steps[j][1] !== st.steps[j][1]) send('step' + (j + 1) + '_repeats', steps[j][1]);
            }
        }
        qa('.ml-seg button').forEach(function (b) {
            b.addEventListener('click', function () {
                var p = +b.getAttribute('data-part');
                if (p !== st.steps[st.edit][0]) send('step' + (st.edit + 1) + '_part', p);
                if (p < LOOP && st.edit < 15) { st.edit++; drawSong(st); }   // click through a song's parts
            });
        });
        [['.ml-rep-minus', -1], ['.ml-rep-plus', 1]].forEach(function (d) {
            q(d[0]).addEventListener('click', function () {
                var e = st.steps[st.edit], r = clamp(e[1] + d[1], 1, 16);
                if (e[0] < LOOP && r !== e[1]) send('step' + (st.edit + 1) + '_repeats', r);
            });
        });
        q('.ml-ins').addEventListener('click', function () {   // a new step here; the last one falls off
            if (locked(st)) return;
            var e = st.steps[st.edit], s = st.steps.map(function (x) { return x.slice(); });
            s.splice(st.edit, 0, [e[0] < LOOP ? e[0] : 0, 1]);
            writeSteps(s.slice(0, 16));
        });
        q('.ml-del').addEventListener('click', function () {   // the next steps move up; the end fills with Loop
            if (locked(st)) return;
            var s = st.steps.map(function (x) { return x.slice(); });
            s.splice(st.edit, 1);
            s.push([LOOP, 1]);
            writeSteps(s);
        });
        q('.ml-songsw button').addEventListener('click', function () { send('song', st.port.song ? 0 : 1); });

        if (window.ResizeObserver) {
            var ro = new ResizeObserver(function (es) {
                es.forEach(function (e) { drawLane(st, +e.target.closest('.ml-lane').getAttribute('data-track') - 1); });
            });
            qa('.ml-lane canvas').forEach(function (c) { ro.observe(c); });
        }
    }
}
