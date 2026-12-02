#pragma once
#include <cstdint>

namespace ouro {
constexpr int      kTracks = 4, kParts = 4;   // parts A-D, each with its own kTracks tracks
constexpr int      kSteps = 16, kStepLoop = 4, kStepStop = 5;   // the song's steps: a part (0-3), Loop or Stop
constexpr float    kFadeInMs = 3.0f, kPunchOutFadeMs = 5.0f, kRampMs = 15.0f;
constexpr float    kMinLoopMs = 100.0f, kMaxLoopSeconds = 300.0f, kHistoryMs = 250.0f;
constexpr float    kTrimRestMs = 150.0f;    // a trim move is heard once its knob rests this long
constexpr float    kTrimMarginMs = 1000.0f; // the first loop's raw audio kept before its first press and after its close
constexpr float    kPreRollMs = 10.0f;      // an auto-record start keeps this much before the crossing
constexpr float    kSyncGraceMs = 150.0f;   // Sync: a press this late after a bar line counts as on it
constexpr float    kSilenceFloor = 5.0e-4f, kSoftClipKnee = 0.7079f, kMaxBudgetMb = 400.0f;
constexpr uint32_t kMaxPendingOps = 32;
constexpr uint32_t kWaveChunk = 256;         // samples per waveform bin (Looper::waveBars)
constexpr uint32_t kWaveScanPerBlock = 4096; // a rescanned track's samples per process() call
constexpr float    kCentre = 0.70710678f;   // -3 dB: the constant-power pan law's centre, the mix's last gain
constexpr float    kSnapDefault = 0.25f, kSnapMax = 0.5f;   // Snap: a fraction of a loop (see Looper::setSnap)
inline uint32_t msToSamples(float ms, double sr) { return uint32_t(ms * sr / 1000.0 + 0.5); }
}
