// The MOD face's waveform frame: the current part's four tracks as one Int vector, which MentalLooperPlugin sends as a
// patch:Set (<plugin>#face) on its events-out port. The face script decodes it (parseFrame in script-mental-looper.js).
#pragma once
#include "dsp/Looper.hpp"

#include <algorithm>
#include <cmath>

namespace ouro {

constexpr uint32_t kFaceFrameVersion = 1, kFaceBarsPerLoop = 64, kFaceMaxBars = 512, kFaceFirstTakeBarsPerSec = 10;
constexpr uint32_t kFaceFrameCap = 4 + kTracks * (6 + 2 * kFaceMaxBars) + 1;

// Writes at most kFaceFrameCap ints, returns the count. Layout:
//   [version, part, mask (bit p*4 + t: part p's track t holds audio), loop ms (0 before the first loop)], then per track
//   [state (0 empty, 1 recording, 2 playing, 3 overdubbing), stereo, layers, loops, bpl, n], n left bars, then n right
//   bars if stereo (0..255); last, the song's pass (Looper::songPass: passes of the playing step done).
// bpl: bars per loop (> 0); < 0: -bpl loops per bar (a track of more than kFaceMaxBars loops); 0: the first take, its
// n bars spread over its length so far. Playing or overdubbing the bars span the whole track (loops); recording onto
// the loop they span the take so far (up to its playhead) within ceil(take / L) loops.
inline uint32_t faceFrame(const Looper& e, int32_t* out)
{
    uint32_t w = 0;
    int32_t mask = 0;
    for (int p = 0; p < kParts; ++p)
        for (int t = 0; t < kTracks; ++t)
            if (e.hasAudio(p, t)) mask |= int32_t(1) << (p * kTracks + t);
    const uint32_t L = e.loopLength();
    const double sr = e.sampleRate();
    out[w++] = int32_t(kFaceFrameVersion);
    out[w++] = e.part();
    out[w++] = mask;
    out[w++] = L && sr > 0.0 ? int32_t(std::lround(double(L) / sr * 1000.0)) : 0;
    uint8_t bars[kFaceMaxBars];
    for (int t = 0; t < kTracks; ++t)
    {
        const TrackState st = e.state(t);
        int32_t loops = 0, bpl = 0;
        uint32_t n = 0;
        double spb = 0.0;                                // samples per bar
        if (L && st != TrackState::Empty)
        {
            const bool rec = st == TrackState::Recording;   // onto the loop: the take so far
            const uint64_t len = rec ? e.trackPosition(t) : e.trackLength(t);
            loops = int32_t(std::max<uint64_t>(1, (len + L - 1) / L));
            if (loops <= int32_t(kFaceMaxBars))
            {
                bpl = int32_t(std::min<uint32_t>(kFaceBarsPerLoop, std::max<uint32_t>(1, kFaceMaxBars / uint32_t(loops))));
                spb = double(L) / bpl;
            }
            else
            {
                bpl = -int32_t((uint32_t(loops) + kFaceMaxBars - 1) / kFaceMaxBars);
                spb = double(L) * -bpl;
            }
            n = uint32_t(std::min<double>(kFaceMaxBars, std::ceil(double(len) / spb)));
        }
        else if (st == TrackState::Recording && sr > 0.0)   // the first take: no loop yet
        {
            const uint32_t rs = e.recordedSamples();
            n = uint32_t(std::min<double>(kFaceMaxBars, std::ceil(double(rs) * kFaceFirstTakeBarsPerSec / sr)));
            spb = n ? double(rs) / n : 0.0;
        }
        const bool stereo = st != TrackState::Empty && e.isStereo(t);
        out[w++] = int32_t(st);
        out[w++] = stereo;
        out[w++] = int32_t(e.layerCount(t));
        out[w++] = loops;
        out[w++] = bpl;
        const uint32_t at = w++;                         // n, once waveBars() has said how many
        n = n ? e.waveBars(t, 0, bars, n, spb) : 0;
        out[at] = int32_t(n);
        for (uint32_t k = 0; k < n; ++k) out[w++] = bars[k];
        if (stereo && n)
        {
            e.waveBars(t, 1, bars, n, spb);
            for (uint32_t k = 0; k < n; ++k) out[w++] = bars[k];
        }
    }
    out[w++] = int32_t(e.songPass());
    return w;
}

}  // namespace ouro
