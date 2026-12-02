/*
 * Mental Looper — 4-track looper LV2 plugin for the MOD Dwarf.
 * Stereo in / stereo out (each track panned; a take is kept in stereo only when its right side had its own sound),
 * plus a click out. The plugin maps ports and footswitch gestures onto the
 * engine (dsp/Looper.hpp); it makes no DSP decisions of its own.
 */
#pragma once

#include "DistrhoPlugin.hpp"
#include "hmi/alabs-hmi-widgets.h"
#include "dsp/Looper.hpp"
#include "pieces/PieceWorker.hpp"
#include "hmi/HmiBridge.hpp"
#include "hmi/LoopWidget.hpp"
#include "hmi/SongWidget.hpp"
#include "hmi/PiecesWidget.hpp"
#include "hmi/TrimWidget.hpp"
#include "hmi/FaceView.hpp"
#include "hmi/FaceFrame.hpp"
#include "src/lv2/atom-forge.h"
#include "src/lv2/patch.h"
#include "src/lv2/urid.h"
#include "hmi/lv2-hmi.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <memory>

START_NAMESPACE_DISTRHO

// Flush denormals on the audio thread (denormals cost ~100x on x86 and cause xruns).
#if defined(__SSE2__) || defined(__x86_64__) || defined(_M_X64)
  #include <xmmintrin.h>
  #include <pmmintrin.h>
  static inline void flushDenormals() {
      _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
      _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
  }
#elif defined(__aarch64__)
  static inline void flushDenormals() {
      uint64_t fpcr; __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
      __asm__ __volatile__("msr fpcr, %0" :: "r"(fpcr | (1ULL << 24)));  // FZ bit
  }
#elif defined(__arm__) && defined(__ARM_FP)   // 32-bit ARM with VFP (the MOD Duo): scalar VFP honours FPSCR.FZ, NEON always flushes
  static inline void flushDenormals() {
      uint32_t fpscr; __asm__ __volatile__("vmrs %0, fpscr" : "=r"(fpscr));
      __asm__ __volatile__("vmsr fpscr, %0" :: "r"(fpscr | (1U << 24)));  // FZ bit
  }
#else
  static inline void flushDenormals() {}
#endif

static_assert(!(DISTRHO_PLUGIN_WANT_STATE || DISTRHO_PLUGIN_WANT_MIDI_INPUT || DISTRHO_PLUGIN_WANT_MIDI_OUTPUT
                || DISTRHO_PLUGIN_WANT_LATENCY),
              "paramFromLv2Index assumes no LV2 event ports but time position's and the patch output, and no latency port");

// LV2 index of the first parameter: after the audio ports, DPF's events-in port (time position) and events-out port
// (the face's patch messages); no state, MIDI or latency ports.
constexpr uint32_t kLv2FirstParam = DISTRHO_PLUGIN_NUM_INPUTS + DISTRHO_PLUGIN_NUM_OUTPUTS + DISTRHO_PLUGIN_WANT_TIMEPOS
                                    + DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT;

// LV2 port index -> parameter index.
constexpr uint32_t paramFromLv2Index(uint32_t lv2Index)
{
    return lv2Index - kLv2FirstParam;
}

// Symbols are kept: pedalboards save ports by symbol. The order changed in the beta for pan (Pan after Volume, Pan 1-4
// after Volume 1-4).
enum ParamIndex {
    kParamRec = 0, kParamStopClear, kParamTrack, kParamOnOff, kParamVolume, kParamPan,
    kParamUndo, kParamRedo, kParamClearTrack, kParamClearAll,
    kParamOn1, kParamOn2, kParamOn3, kParamOn4,
    kParamVolume1, kParamVolume2, kParamVolume3, kParamVolume4,
    kParamPan1, kParamPan2, kParamPan3, kParamPan4,
    kParamAfterRec, kParamDry, kParamTail, kParamHoldTime, kParamBudget,
    kParamOffset, kParamTriggerLatency,
    kParamStopPlay, kParamStopMode, kParamFadeTime, kParamAutoRec, kParamThreshold, kParamDoubleTap,
    kParamSync, kParamClick, kParamClickLevel, kParamLength,
    kParamPart, kParamSong, kParamStep, kParamStepPart, kParamStepRepeats,
    // The song's steps, hidden: saved with the pedalboard (the Step proxies edit them).
    kParamStep1Part, kParamStep1Repeats, kParamStep2Part, kParamStep2Repeats, kParamStep3Part, kParamStep3Repeats,
    kParamStep4Part, kParamStep4Repeats, kParamStep5Part, kParamStep5Repeats, kParamStep6Part, kParamStep6Repeats,
    kParamStep7Part, kParamStep7Repeats, kParamStep8Part, kParamStep8Repeats, kParamStep9Part, kParamStep9Repeats,
    kParamStep10Part, kParamStep10Repeats, kParamStep11Part, kParamStep11Repeats, kParamStep12Part, kParamStep12Repeats,
    kParamStep13Part, kParamStep13Repeats, kParamStep14Part, kParamStep14Repeats, kParamStep15Part, kParamStep15Repeats,
    kParamStep16Part, kParamStep16Repeats,
    // Saved pieces; Piece (hidden) is the piece last saved or loaded, which the pedalboard's first run loads.
    kParamSlot, kParamSave, kParamLoad, kParamPiece,
    // Trimming the first loop, and starting from a file (page 2's second set of knobs; trim design).
    kParamFile, kParamTrimStart, kParamTrimEnd,
    // The MOD face's outputs (hidden; modgui.ttl monitors them): hmi/FaceView.hpp.
    kParamProgress, kParamProgressLoops, kParamLooper, kParamTakeSecs, kParamSongStep,
    kParamBypass,
    // Added after the first release: new ports go at the end. Read every block (fPrev stops at Bypass).
    kParamSnap,
    // The studio face: + NEW (B's double-tap on the selected track), and each track's playhead (hidden outputs).
    kParamNewPart, kParamPos1, kParamPos2, kParamPos3, kParamPos4,
    kNumParams
};

enum GroupId { kGroupPerform = 0, kGroupTracks, kGroupSettings, kGroupSong, kGroupPieces };

class MentalLooperPlugin : public Plugin
{
public:
    MentalLooperPlugin() : Plugin(kNumParams, 0, 0)
    {
        for (uint32_t i = 0; i < kNumParams; ++i)
        {
            Parameter p;
            initParameter(i, p);
            fVal[i] = p.ranges.def;
        }
        fEngine.init(getSampleRate(), getBufferSize());   // the only allocation: never in run()
        buildTicks(getSampleRate());
        // LV2 only (null for VST3/CLAP): the host's optional HMI features.
        if (const auto* f = static_cast<const LV2_Feature* const*>(d_nextLv2Features))
            for (; *f != nullptr; ++f)
            {
                if (std::strcmp((*f)->URI, LV2_HMI__WidgetControl) == 0)
                    fHmi.setFeature(static_cast<const LV2_HMI_WidgetControl*>((*f)->data));
                else if (std::strcmp((*f)->URI, ALABS_HMI__WidgetDraw) == 0)
                    fWidgetDraw = static_cast<const ALABS_HMI_WidgetDraw*>((*f)->data);
                else if (std::strcmp((*f)->URI, LV2_URID__map) == 0)
                {
                    const auto* map = static_cast<const LV2_URID_Map*>((*f)->data);
                    lv2_atom_forge_init(&fForge, map);
                    fUridSet = map->map(map->handle, LV2_PATCH__Set);
                    fUridProperty = map->map(map->handle, LV2_PATCH__property);
                    fUridValue = map->map(map->handle, LV2_PATCH__value);
                    fUridFace = map->map(map->handle, DISTRHO_PLUGIN_URI "#face");
                }
            }
    }

    ~MentalLooperPlugin() override { haltPieces(); }

    const ouro::Looper& engine() const { return fEngine; }

    // LV2 events out (d_lv2PluginWriteEvents, after each run()): the face's frame (hmi/FaceFrame.hpp) as a patch:Set of
    // <uri>#face, at most 10 times a second while something changes and once a second regardless (a browser tab that
    // missed messages catches up). Returns the bytes written: 0 without a URID map (VST3/CLAP), while the engine is lent
    // to a load, when nothing is due, or when space is short (it goes out next time).
    uint32_t writeFaceEvents(void* buf, uint32_t space)
    {
        // A host that gives less room than the largest frame (one that ignores rsz:minimumSize) gets no frames: the forge
        // would write a vector header whose elements don't fit.
        if (fUridFace == 0 || fLent || space < 128 + sizeof fFrame) return 0;
        const double sr = getSampleRate();
        bool changing = fEngine.changes() != fFaceChanges || fEngine.part() != fFacePart || fEngine.songPass() != fFacePass;
        for (int t = 0; t < ouro::kTracks && !changing; ++t)
        {
            const ouro::TrackState st = fEngine.state(t);
            changing = st == ouro::TrackState::Recording || st == ouro::TrackState::Overdubbing || fEngine.pendingOps(t);
        }
        if (fFaceSince < sr && !(changing && fFaceSince >= sr / 10.0)) return 0;
        const uint32_t n = ouro::faceFrame(fEngine, fFrame);
        LV2_Atom_Forge_Frame frame;
        lv2_atom_forge_set_buffer(&fForge, static_cast<uint8_t*>(buf), space);
        if (!lv2_atom_forge_frame_time(&fForge, 0) || !lv2_atom_forge_object(&fForge, &frame, 0, fUridSet)
            || !lv2_atom_forge_key(&fForge, fUridProperty) || !lv2_atom_forge_urid(&fForge, fUridFace)
            || !lv2_atom_forge_key(&fForge, fUridValue)
            || !lv2_atom_forge_vector(&fForge, sizeof(int32_t), fForge.Int, n, fFrame))
            return 0;
        lv2_atom_forge_pop(&fForge, &frame);
        fFaceSince = 0;
        fFaceChanges = fEngine.changes();
        fFacePart = fEngine.part();
        fFacePass = fEngine.songPass();
        return fForge.offset;
    }
    int selectedTrack() const { return fSel; }   // 0-3

    // The pieces status line (the audio thread: a fixed buffer, integers only): a load's progress, SAVING, a status or
    // question set by run(), else the selected slot's.
    const char* pieceStatus() const
    {
        if (fSave != kNoSave) return "SAVING";
        if (fLoading) std::snprintf(fStatus, sizeof fStatus, "LOADING %d%%", int(fWorker.progress() * 100.0f));
        else if (!fStatusLeft)
        {
            const int slot = std::min(16, std::max(1, int(std::lround(fVal[kParamSlot]))));
            std::snprintf(fStatus, sizeof fStatus, "%d %s", slot, fWorker.fullSlots() >> (slot - 1) & 1u ? "FULL" : "EMPTY");
        }
        return fStatus;
    }
    bool pieceLoading() const { return fLoading; }   // from Load (the stop) to the result; a file's too
    // The Trim widget's line: a file loading (its name and progress), a status (CLEAR FIRST, NOT A WAV, LOAD ERROR), the
    // entry under File while it is not the one acted on, the open trim's file name or TAKE and its length, else the entry
    // under File (or -). Audio thread: a fixed buffer.
    const char* trimLine() const
    {
        if (fLoading)
        {
            if (!fFileLoading) { std::snprintf(fTrimText, sizeof fTrimText, "LOADING %d%%", int(fWorker.progress() * 100.0f)); return fTrimText; }
            std::snprintf(fTrimText, sizeof fTrimText, "%.15s %d%%", fFileName, int(fWorker.progress() * 100.0f));
            return fTrimText;
        }
        if (fTrimMsgLeft) return fTrimMsg;
        const char* n = fFileSel ? fWorker.listName(fFileSel - 1) : "";
        if (fFileSel != fFileDone && *n) return n;
        const ouro::Looper::TrimInfo t = fEngine.trim();
        if (t.open)
        {
            std::snprintf(fTrimText, sizeof fTrimText, "%.14s %.2fs", t.file ? fFileName : "TAKE",
                          double(t.end - t.start) / getSampleRate());
            return fTrimText;
        }
        return *n ? n : "-";
    }
    int loadedPiece() const { return std::min(16, std::max(0, int(std::lround(fVal[kParamPiece])))); }   // 0: none

    // LV2 extension callbacks (MentalLooperPlugin.cpp), from non-RT host threads,
    // possibly while run() runs: share state with run() through atomics only.
    void hmiAddressed(uint32_t lv2Index, LV2_HMI_Addressing a, const LV2_HMI_AddressingInfo* info)
    {
        int p = hmiPort(lv2Index);
        if (p >= 0 && info != nullptr) fHmi.addressed(ouro::HmiPort(p), a, uint32_t(info->caps));
    }
    void hmiUnaddressed(uint32_t lv2Index)
    {
        int p = hmiPort(lv2Index);
        if (p >= 0) fHmi.unaddressed(ouro::HmiPort(p));
    }

    void widgetShown(const char* symbol, ALABS_HMI_Widget w, const ALABS_HMI_WidgetArea* area)
    {
        const uint8_t kind = symbol == nullptr ? 0 : std::strcmp(symbol, "song_steps") == 0 ? 1 : std::strcmp(symbol, "piece_slots") == 0 ? 2
                           : std::strcmp(symbol, "trim") == 0 ? 3 : 0;
        if (fWidgetDraw == nullptr || w == nullptr || area == nullptr || symbol == nullptr || (kind == 0 && std::strcmp(symbol, "loop") != 0)
            || area->pixelFormat != ALABS_HMI_PixelFormat_Mono1
            || area->width == 0 || area->width > kMaxW || area->height == 0 || area->height > kMaxH)
            return;
        // Take a free slot, write its size, publish the handle last. Every showing gets a new
        // handle, so run() redraws the whole area whenever the handle differs from the one it drew.
        for (auto& s : fSlots)
            if (s.handle.load(std::memory_order_acquire) == nullptr)
            {
                s.w.store(area->width, std::memory_order_relaxed);
                s.h.store(area->height, std::memory_order_relaxed);
                s.kind.store(kind, std::memory_order_relaxed);
                s.handle.store(w, std::memory_order_release);
                return;
            }
    }

    void widgetHidden(ALABS_HMI_Widget w)
    {
        // Null the handle, then wait out a run() that loaded it just before: when this returns,
        // no draw_bitmap for w is running or will start. run() holds `drawing` only for one render+draw.
        for (auto& s : fSlots)
        {
            ALABS_HMI_Widget expected = w;
            if (w != nullptr && s.handle.compare_exchange_strong(expected, nullptr))
                while (s.drawing.load()) {}              // spin: std::this_thread is missing on MinGW win32-threads
        }
    }

protected:
    static int hmiPort(uint32_t lv2Index)
    {
        if (lv2Index < kLv2FirstParam) return -1;
        switch (paramFromLv2Index(lv2Index)) {
        case kParamRec:      return ouro::kHmiRec;
        case kParamStopClear: return ouro::kHmiStop;
        case kParamRedo:     return ouro::kHmiRedo;
        case kParamOnOff:    return ouro::kHmiOnOff;
        case kParamVolume:   return ouro::kHmiVolume;
        case kParamFile:     return ouro::kHmiFile;
        case kParamTrimStart: return ouro::kHmiTrimStart;
        case kParamTrimEnd:  return ouro::kHmiTrimEnd;
        default:             return -1;
        }
    }

    const char* getLabel()       const override { return DISTRHO_PLUGIN_NAME; }
    const char* getMaker()       const override { return DISTRHO_PLUGIN_BRAND; }
    const char* getHomePage()    const override { return PLUGIN_HOMEPAGE; }
    const char* getLicense()     const override { return "ISC"; }
    uint32_t    getVersion()     const override
    {
        // Injected by the Makefile from the top-level VERSION file.
#ifdef PLUGIN_VERSION_MAJOR
        return d_version(PLUGIN_VERSION_MAJOR, PLUGIN_VERSION_MINOR, PLUGIN_VERSION_MICRO);
#else
        return d_version(0, 0, 0);
#endif
    }
    const char* getDescription() const override { return "A 4-track looper."; }

    int64_t getUniqueId() const override
    {
        // Must match DISTRHO_PLUGIN_UNIQUE_ID in DistrhoPluginInfo.h.
#ifdef MENTAL_LOOPER_BETA
        return d_cconst('d', 'M', 'e', 'B');
#else
        return d_cconst('d', 'M', 'e', 'L');
#endif
    }

    void initAudioPort(bool input, uint32_t index, AudioPort& port) override
    {
        if (!input && index == 2)               // the click, on its own output (ttl symbol lv2_click_out)
        {
            port.name = "Click"; port.symbol = "click_out"; port.groupId = kPortGroupNone;
            return;
        }
        port.groupId = kPortGroupStereo;        // the inputs and the loops: left, right
        Plugin::initAudioPort(input, index, port);
    }

    void initPortGroup(uint32_t groupId, PortGroup& pg) override
    {
        // The gN_ prefixes pin the band order in MOD (alphabetical by symbol).
        switch (groupId)
        {
        case kGroupPerform:  pg.name = "Perform";  pg.symbol = "g1_perform";  break;
        case kGroupTracks:   pg.name = "Tracks";   pg.symbol = "g2_tracks";   break;
        case kGroupSettings: pg.name = "Settings"; pg.symbol = "g3_settings"; break;
        case kGroupSong:     pg.name = "Song";     pg.symbol = "g4_song";     break;
        case kGroupPieces:   pg.name = "Pieces";   pg.symbol = "g5_pieces";   break;
        default: Plugin::initPortGroup(groupId, pg); break;
        }
    }

    void initParameter(uint32_t index, Parameter& p) override
    {
        if (index == kParamBypass)
        {
            p.initDesignation(kParameterDesignationBypass);
            return;
        }
        if (index == kParamSnap)                // % of a loop: the engine's Snap (Looper::setSnap)
        {
            p.symbol = "snap";
            p.name = "Snap";
            p.unit = "%";
            p.ranges.min = 0; p.ranges.max = ouro::kSnapMax * 100; p.ranges.def = ouro::kSnapDefault * 100;
            p.groupId = kGroupSettings;
            p.hints = kParameterIsAutomatable | kParameterIsInteger;
            return;
        }
        if (index == kParamNewPart)             // momentary, written by the face's + NEW
        {
            p.symbol = "new_part";
            p.name = "New Part";
            p.ranges.min = 0; p.ranges.max = 1; p.ranges.def = 0;
            p.hints = kParameterIsAutomatable | kParameterIsTrigger | kParameterIsInteger | kParameterIsHidden;
            return;
        }
        if (index >= kParamPos1 && index <= kParamPos4)   // track n's position in loops (the first take: seconds)
        {
            const unsigned t = index - kParamPos1 + 1;
            char sym[16], name[16];
            std::snprintf(sym, sizeof sym, "pos_%u", t);
            std::snprintf(name, sizeof name, "Position %u", t);
            p.symbol = sym;
            p.name = name;
            p.ranges.min = p.ranges.def = 0; p.ranges.max = 4096;
            p.hints = kParameterIsOutput | kParameterIsHidden;
            return;
        }
        if (index >= kParamProgress && index <= kParamSongStep)
        {
            static const char* const syms[] = {"progress", "progress_loops", "looper", "take_secs", "song_step"};
            static const char* const names[] = {"Progress", "Progress Loops", "Looper", "Take Seconds", "Song Step"};
            static const float mins[] = {0, 1, 0, 0, 0}, maxs[] = {1, 4096, 6, 599, 16};
            const uint32_t k = index - kParamProgress;
            p.symbol = syms[k];
            p.name = names[k];
            p.ranges.min = p.ranges.def = mins[k]; p.ranges.max = maxs[k];
            p.hints = kParameterIsOutput | kParameterIsHidden | (k ? kParameterIsInteger : 0);
            return;
        }
        if (index >= kParamStep1Part && index <= kParamStep16Repeats)   // step1_part, step1_repeats, ...: A x1, then Loop
        {
            const unsigned s = (index - kParamStep1Part) / 2 + 1;
            const bool reps = (index - kParamStep1Part) % 2;
            char sym[32], name[32];
            std::snprintf(sym, sizeof sym, reps ? "step%u_repeats" : "step%u_part", s);
            std::snprintf(name, sizeof name, reps ? "Step %u Repeats" : "Step %u Part", s);
            p.symbol = sym;
            p.name = name;
            p.ranges.min = reps ? 1 : 0; p.ranges.max = reps ? 16 : ouro::kStepStop;
            p.ranges.def = reps ? 1 : s == 1 ? 0 : ouro::kStepLoop;
            p.groupId = kGroupSong;
            p.hints = kParameterIsAutomatable | kParameterIsInteger | kParameterIsHidden;
            return;
        }
        enum { Trig, Bool, Int, Enum, Db, Ms };
        struct Def { const char* symbol; const char* name; int kind; float min, max, def; const char* unit; };
        static const Def defs[kParamStep1Part] = {
            {"rec",             "Rec/Undo",           Bool, 0, 1, 0, ""},
            {"stop_clear",      "Stop/Clear",         Bool, 0, 1, 0, ""},
            {"track",           "Track",              Enum, 1, 4, 1, ""},
            {"onoff",           "On/Off",             Trig, 0, 1, 0, ""},
            {"volume",          "Volume",             Db,  -60, 6, 0, "dB"},
            {"pan",             "Pan",                Int, -100, 100, 0, ""},
            {"undo",            "Undo",               Trig, 0, 1, 0, ""},
            {"redo",            "Redo",               Trig, 0, 1, 0, ""},
            {"clear_track",     "Clear Track",        Trig, 0, 1, 0, ""},
            {"clear_all",       "Clear All",          Trig, 0, 1, 0, ""},
            {"on_1",            "On 1",               Bool, 0, 1, 1, ""},
            {"on_2",            "On 2",               Bool, 0, 1, 1, ""},
            {"on_3",            "On 3",               Bool, 0, 1, 1, ""},
            {"on_4",            "On 4",               Bool, 0, 1, 1, ""},
            {"volume_1",        "Volume 1",           Db,  -60, 6, 0, "dB"},
            {"volume_2",        "Volume 2",           Db,  -60, 6, 0, "dB"},
            {"volume_3",        "Volume 3",           Db,  -60, 6, 0, "dB"},
            {"volume_4",        "Volume 4",           Db,  -60, 6, 0, "dB"},
            {"pan_1",           "Pan 1",              Int, -100, 100, 0, ""},
            {"pan_2",           "Pan 2",              Int, -100, 100, 0, ""},
            {"pan_3",           "Pan 3",              Int, -100, 100, 0, ""},
            {"pan_4",           "Pan 4",              Int, -100, 100, 0, ""},
            {"after_rec",       "After Rec",          Enum, 0, 1, 0, ""},
            {"dry",             "Dry",                Db,  -60, 6, -60, "dB"},
            {"tail",            "Tail",               Ms,   0, 500, 50, "ms"},
            {"hold_time",       "Hold Time",          Ms, 200, 2000, 500, "ms"},
            {"budget",          "Undo Budget",        Ms,  16, 400, 200, "MB"},
            {"offset",          "Overdub earlier by", Ms,   0, 30, 0, "ms"},
            {"trigger_latency", "Trigger Latency",    Ms,   0, 50, 3, "ms"},
            {"stop_play",       "Stop/Play",          Trig, 0, 1, 0, ""},
            {"stop_mode",       "Stop Mode",          Enum, 0, 2, 0, ""},
            {"fade_time",       "Fade Time",          Ms, 0.5f, 10, 3, "s"},
            {"auto_rec",        "Auto Rec",           Bool, 0, 1, 0, ""},
            {"threshold",       "Threshold",          Db, -60, -10, -40, "dB"},
            {"double_tap",      "Double-Tap",         Ms, 150, 600, 400, "ms"},
            {"sync",            "Sync",               Enum, 0, 1, 0, ""},
            {"click",           "Click",              Bool, 0, 1, 0, ""},
            {"click_level",     "Click Level",        Db, -40, 0, -10, "dB"},
            {"length",          "Length",             Enum, 0, 16, 0, ""},
            {"part",            "Part",               Enum, 0, 3, 0, ""},
            {"song",            "Song",               Bool, 0, 1, 0, ""},
            {"step",            "Step",               Enum, 1, 16, 1, ""},
            {"step_part",       "Step Part",          Enum, 0, 5, 0, ""},
            {"step_repeats",    "Step Repeats",       Int,  1, 16, 1, ""},
        };
        static const Def pieces[] = {           // after the steps
            {"slot",            "Slot",               Enum, 1, 16, 1, ""},
            {"save",            "Save",               Trig, 0, 1, 0, ""},
            {"load",            "Load",               Trig, 0, 1, 0, ""},
            {"piece",           "Piece",              Int,  0, 16, 0, ""},
            {"file",            "File",               Int, -1048576, 1048576, 0, ""},
            {"trim_start",      "Trim Start",         Int, -1048576, 1048576, 0, ""},
            {"trim_end",        "Trim End",           Int, -1048576, 1048576, 0, ""},
        };
        const Def& d = index >= kParamSlot ? pieces[index - kParamSlot] : defs[index];
        p.symbol = d.symbol;
        p.name = d.name;
        p.unit = d.unit;
        p.ranges.min = d.min; p.ranges.max = d.max; p.ranges.def = d.def;
        p.groupId = index >= kParamSlot ? kGroupPieces : index <= kParamClearAll || index == kParamStopPlay ? kGroupPerform
                  : index <= kParamPan4 ? kGroupTracks : index >= kParamPart ? kGroupSong : kGroupSettings;
        p.hints = kParameterIsAutomatable;
        if (index == kParamPiece) p.hints |= kParameterIsHidden;   // saved with the pedalboard, never shown
        switch (d.kind)
        {
        case Trig: p.hints |= kParameterIsTrigger | kParameterIsInteger; break;   // includes boolean
        case Bool: p.hints |= kParameterIsBoolean | kParameterIsInteger; break;
        case Int:  p.hints |= kParameterIsInteger; break;
        case Enum:
        {
            const uint8_t n = index == kParamTrack || index == kParamPart ? 4 : index == kParamStopMode ? 3
                            : index == kParamLength ? 17 : index == kParamStepPart ? 6
                            : index == kParamStep || index == kParamSlot ? 16 : 2;
            static const char* const trackNames[] = {"Track 1", "Track 2", "Track 3", "Track 4"};
            static const char* const afterNames[] = {"Rec > Play", "Rec > Dub"};
            static const char* const stopNames[] = {"Instant", "End of loop", "Fade"};
            static const char* const syncNames[] = {"Off", "Bars"};
            static const char* const partNames[] = {"A", "B", "C", "D", "Loop", "Stop"};
            static const char* const lengthNames[] = {"Free", "1 bar", "2 bars", "3 bars", "4 bars", "5 bars", "6 bars",
                "7 bars", "8 bars", "9 bars", "10 bars", "11 bars", "12 bars", "13 bars", "14 bars", "15 bars", "16 bars"};
            static const char* const numNames[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13",
                "14", "15", "16"};
            p.hints |= kParameterIsInteger;
            p.enumValues.count = n;
            p.enumValues.restrictedMode = true;
            p.enumValues.values = new ParameterEnumerationValue[n];
            for (uint8_t k = 0; k < n; ++k)
            {
                p.enumValues.values[k].value = d.min + k;
                p.enumValues.values[k].label = index == kParamTrack ? trackNames[k] : index == kParamStopMode ? stopNames[k]
                                             : index == kParamSync ? syncNames[k] : index == kParamLength ? lengthNames[k]
                                             : index == kParamPart || index == kParamStepPart ? partNames[k]
                                             : index == kParamStep || index == kParamSlot ? numNames[k] : afterNames[k];
            }
            break;
        }
        default: break;
        }
    }

    float getParameterValue(uint32_t index) const override { return fVal[index]; }

    void setParameterValue(uint32_t index, float value) override { fVal[index] = value; }

    void activate() override
    {
        haltPieces();
        fEngine.reset();
        fFirst = true;
        fHold = 0; fBHold = 0; fBHeld = fBDone = fBTapPending = false;
        fHeld = fDone = fTapPending = fCRestart = false;
        fSinceTap = 0;
        fFaceAcc = 0;
        fFaceSince = UINT32_MAX;
        fNewPartPrev = 0.0f;
        fTrimRecent[0] = fTrimRecent[1] = 0.0f;
        fTrimMsgLeft = 0;
    }

    void sampleRateChanged(double sr) override
    {
        haltPieces();
        fEngine.init(sr, getBufferSize());      // non-RT; re-reserves for the new rate
        buildTicks(sr);
        fFirst = true;                          // the fresh engine takes every value again
    }

    void run(const float** inputs, float** outputs, uint32_t frames) override
    {
        flushDenormals();

        const auto on = [this](uint32_t i) { return fVal[i] > 0.5f; };
        fFaceSince = fFaceSince > UINT32_MAX - frames ? UINT32_MAX : fFaceSince + frames;
        const auto request = [this](uint32_t i, float v) { fVal[i] = v; fPrev[i] = v; requestParameterValueChange(i, v); };
        const auto num = [this](uint32_t i, int lo, int hi) { return std::min(hi, std::max(lo, int(std::lround(fVal[i])))); };

        // A load, from its start to its result: nothing reaches the engine. Presses, and the ports the load sets from the
        // piece, are dropped (fPrev takes fVal, C's gesture ends); any other setting waits for the result (its fPrev
        // stays). The worker checks the slot, then asks for the engine, lent once it has stopped; from then to the
        // result run() makes no engine call: the output is the dry input at Dry's level.
        if (fLoading)
        {
            const Result r = fWorker.poll();
            if (r == Result::None)
            {
                if (!fLent && fWorker.wantsEngine() && (fEngine.transport() == ouro::Transport::Stopped || fEngine.empty()))
                {
                    fWorker.lendEngine();
                    fLent = true;
                }
                for (uint32_t i = 0; i < kParamBypass; ++i) if (droppedDuringLoad(i)) fPrev[i] = fVal[i];
                fNewPartPrev = fVal[kParamNewPart];   // + NEW is a press: dropped too
                fTapPending = fCRestart = false; fHeld = on(kParamStopClear); fDone = true;
                fBHeld = on(kParamRec); fBDone = true; fBTapPending = false;
                fClickAt = -1.0;                // no new tick (a running one ends)
                if (!fLent) fEngine.process(inputs[0], inputs[1], outputs[0], outputs[1], frames);   // the Instant stop ramps out
                else for (uint32_t i = 0; i < frames; ++i)   // the inputs read first: they may share an output's buffer
                {
                    const float x = inputs[0][i], xr = fEngine.rightInputSeen() ? inputs[1][i] : x;   // as the engine's dry
                    outputs[0][i] = ouro::kCentre * (fDryGain * x); outputs[1][i] = ouro::kCentre * (fDryGain * xr);
                }
                renderClick(outputs[2], frames);
                fDrawAcc += frames;
                if (fDrawAcc >= 960) { fDrawAcc %= 960; drawWidgets(); }
                return;
            }
            fLoading = fLent = false;
            if (fFileLoading)                   // a file: it plays at once; no piece is loaded now
            {
                fFileLoading = false;
                if (r == Result::FileLoaded) { fEngine.restart(); request(kParamPiece, 0.0f); }
                else if (r == Result::ListChanged && fWorker.listGeneration() != fLoadGen) fFileDone = -1;   // rebuilt: again
                else if (r != Result::Cancelled) setTrimMsg(r == Result::NotAudio ? "NOT A WAV" : "LOAD ERROR", kUntilReplaced);
                if (fEngine.empty()) request(kParamPiece, 0.0f);
            }
            else if (r == Result::Loaded)
            {
                const ouro::PieceMeta& m = fWorker.loaded();   // valid until the next load
                const char* bars = m.bars == 1 ? "BAR" : "BARS";
                if (std::isfinite(m.bpm) && m.bpm > 0.0f)
                    std::snprintf(fStatus, sizeof fStatus, "%d BPM %u %s", int(std::lround(std::min(m.bpm, 999.0f))), m.bars, bars);
                else std::snprintf(fStatus, sizeof fStatus, "%u %s", m.bars, bars);
                fStatusLeft = kUntilReplaced; fAsk = 0;
                request(kParamPiece, float(fLoadSlot));
                request(kParamSlot, float(fLoadSlot));
                fBaseline = fEngine.changes();  // after importEnd(), whose setters count
            }
            else
            {
                setStatus(r == Result::Empty ? "EMPTY" : r == Result::TooBig ? "TOO BIG" : "LOAD ERROR");
                if (fEngine.empty()) request(kParamPiece, 0.0f);   // no piece (the pedalboard's, or cleared by a read error)
                fPrev[kParamSlot] = fVal[kParamSlot];   // a Slot turned during the load is selected, the status stays
            }
            // The ports the load dropped show the engine (Loaded: the piece): the steps and their proxies here; On 1-4,
            // Volume 1-4, Pan 1-4 and their proxies through the part-change path below; Part and Song follow the engine there too.
            const auto follow = [&](uint32_t i, float v) { if (fVal[i] != v) request(i, v); };
            for (int s = 0; s < ouro::kSteps; ++s)
            {
                follow(kParamStep1Part + 2 * s, float(fEngine.stepPart(s)));
                follow(kParamStep1Part + 2 * s + 1, float(fEngine.stepRepeats(s)));
            }
            const uint32_t sp = kParamStep1Part + 2 * (num(kParamStep, 1, ouro::kSteps) - 1);
            follow(kParamStepPart, fVal[sp]);
            follow(kParamStepRepeats, fVal[sp + 1]);
            fPart = -1;
        }

        // Track selection first: it retargets everything below.
        const int sel = num(kParamTrack, 1, 4) - 1;
        const bool trackChanged = sel != fSel;
        fSel = sel;
        if (fFirst)
            for (uint32_t i = 0; i < kParamBypass; ++i) fPrev[i] = std::nanf("");   // every value counts as changed
        const auto changed = [this](uint32_t i) { return fVal[i] != fPrev[i]; };

        // Settings and per-track ports: drive the engine on change (all of them on the first run). Volume and Pan each
        // have a proxy, the selected track's (k: 0 Volume, 1 Pan).
        static constexpr uint32_t kProxy[2] = {kParamVolume, kParamPan}, kFirst[2] = {kParamVolume1, kParamPan1};
        const auto setLevel = [this](uint32_t k, int t, float v) { if (k) fEngine.setPan(t, v); else fEngine.setVolumeDb(t, v); };
        for (int t = 0; t < 4; ++t)
        {
            if (changed(kParamOn1 + t)) fEngine.setOn(t, on(kParamOn1 + t));
            for (uint32_t k = 0; k < 2; ++k)
                if (changed(kFirst[k] + t))
                {
                    setLevel(k, t, fVal[kFirst[k] + t]);
                    if (t == sel && !changed(kProxy[k])) request(kProxy[k], fVal[kFirst[k] + t]);
                }
        }
        if (changed(kParamAfterRec))      fEngine.setRecToDub(on(kParamAfterRec));
        if (changed(kParamDry))           { fDryGain = ouro::dryGain(fVal[kParamDry]); fEngine.setDryGain(fDryGain); }
        if (changed(kParamTail))          fEngine.setTailMs(fVal[kParamTail]);
        if (changed(kParamBudget))        fEngine.setBudgetMb(fVal[kParamBudget]);
        if (changed(kParamOffset))        fEngine.setAdvanceMs(fVal[kParamOffset]);
        if (changed(kParamTriggerLatency)) fEngine.setTriggerLatencyMs(fVal[kParamTriggerLatency]);
        if (changed(kParamAutoRec))       fEngine.setAutoRec(on(kParamAutoRec));
        if (changed(kParamThreshold))     fEngine.setThresholdDb(fVal[kParamThreshold]);
        if (changed(kParamLength))        fEngine.setFixedBars(uint32_t(std::max(0L, std::lround(fVal[kParamLength]))));
        if (changed(kParamClickLevel))    fClickGain = std::pow(10.0f, fVal[kParamClickLevel] / 20.0f);
        if (changed(kParamStopMode) || changed(kParamFadeTime))   // what a Stop step uses
            fEngine.setStopMode(stopMode(), fVal[kParamFadeTime] * 1000.0f);
        fEngine.setBypass(on(kParamBypass));
        fEngine.setSnap(fVal[kParamSnap] * 0.01f);

        // Sync = Bars: MOD's bar grid, before the presses below so they see this block's grid, then its play/stop
        // edges. The first run and Sync turning on only take MOD's state: neither is an edge. Off: only the flag test.
        fClickAt = -1.0;                        // no tick this block unless followMod finds one
        if (changed(kParamSync)) fEngine.setSync(on(kParamSync));
        if (on(kParamSync)) followMod(changed(kParamSync), on(kParamClick));

        // Volume and Pan proxies: each follows the selected track; a different value written to it goes to that track.
        for (uint32_t k = 0; k < 2; ++k)
        {
            const uint32_t proxy = kProxy[k], n = kFirst[k] + sel;
            if (trackChanged || (fFirst && fVal[proxy] != fVal[n]))
                request(proxy, fVal[n]);
            else if (changed(proxy) && fVal[proxy] != fVal[n])
            {
                setLevel(k, sel, fVal[proxy]);
                request(n, fVal[proxy]);
            }
        }

        // The song: the hidden step ports are the arrangement (every one on the first run, so a loaded song is in place
        // before Song comes on). Step Part and Step Repeats are proxies of the selected step's ports, as Volume is of
        // the selected track's. Part goes before Song: with both changed (a load, a preset) Song on still holds, and a
        // load with Song on starts in step 1's part.
        for (int s = 0; s < ouro::kSteps; ++s)
        {
            const uint32_t i = kParamStep1Part + 2 * s;
            if (changed(i) || changed(i + 1)) fEngine.setStep(s, num(i, 0, ouro::kStepStop), uint32_t(num(i + 1, 1, 16)));
        }
        const int step = num(kParamStep, 1, ouro::kSteps) - 1;
        const uint32_t sp = kParamStep1Part + 2 * step;
        bool edited = false;
        for (uint32_t k = 0; k < 2; ++k)
        {
            const uint32_t proxy = kParamStepPart + k;
            if (changed(kParamStep) || (changed(sp + k) && !changed(proxy))) request(proxy, fVal[sp + k]);
            else if (changed(proxy) && fVal[proxy] != fVal[sp + k]) { request(sp + k, fVal[proxy]); edited = true; }
        }
        if (edited) fEngine.setStep(step, num(sp, 0, ouro::kStepStop), uint32_t(num(sp + 1, 1, 16)));
        if (changed(kParamPart)) fEngine.setPart(num(kParamPart, 0, ouro::kParts - 1));
        if (changed(kParamSong)) fEngine.setSong(on(kParamSong));

        // Triggers and the footswitch act on rising edges only; a trigger held high from the
        // start (previous value NaN on the first run) counts as a press.
        const auto rising = [&](uint32_t i) { return on(i) && !(fPrev[i] > 0.5f); };
        // C's tap on a first recording aborts it, if it still is one (B may have closed it while C was down).
        const auto abortTap = [&] {
            if (fCAborts && fEngine.state(fCTrack) == ouro::TrackState::Recording && fEngine.loopLength() == 0)
                fEngine.clearTrack(fCTrack);
        };
        if (fTapPending && rising(kParamRec))         // B after a tap ends its window: a first recording's abort first
        {
            fTapPending = false;
            abortTap();
        }
        // B acts on the press, and what it did (fBDid) is kept. A second press within the Double-Tap window after a
        // tap, in the tap's part, is a double-tap: it undoes that, then goes to the next part from the tap's track.
        // A first press that came while a first recording was running (it closes it, queues its close, or hands over
        // from it) opens no window: the next press is a plain press, so closing the first loop and pressing B again
        // overdubs.
        const bool bSecond = rising(kParamRec) && fBTapPending && fEngine.part() == fBPart;
        if (rising(kParamRec)) fBTapPending = false;
        if (bSecond)
        {
            using TS = ouro::TrackState;
            const int t = fBTrack;
            if (fBDid == BDid::Started)               // stopped again; a restart waiting (stopped: the only wait) goes
            {
                if (fEngine.transport() == ouro::Transport::Running) fEngine.stop(ouro::StopMode::Instant);
                else fEngine.cancelWait(t);
            }
            else if (fBDid == BDid::Press)
            {
                // An arm or a wait still pending goes (a first recording's waiting close stays), then what landed on
                // t, at the press or since, is undone: a recording it started aborted, an overdub cancelled (Rec > Dub
                // too). undo() acts on the take: dropStart leaves no arm, and the one wait it can leave means nothing
                // landed on t.
                fEngine.dropStart(t);
                const TS now = fEngine.state(t);
                if ((fBWas == TS::Empty && now == TS::Recording) || (fBWas != TS::Overdubbing && now == TS::Overdubbing))
                    fEngine.undo(t);
            }
            fEngine.newPart(t);
        }
        else if (rising(kParamRec))
        {
            const ouro::Transport tp = fEngine.transport();
            const bool newPart = fEngine.newPartTrack() >= 0;    // the press cancels it, and only that
            fBWas = fEngine.state(sel);
            fBNoWindow = false;
            if (fEngine.loopLength() == 0)
                for (int t = 0; t < ouro::kTracks; ++t) fBNoWindow |= fEngine.state(t) == ouro::TrackState::Recording;
            fEngine.pressRec(sel);
            fBDid = newPart || tp == ouro::Transport::Stopping ? BDid::Nothing   // Stopping: the stop is cancelled
                  : tp == ouro::Transport::Stopped ? BDid::Started : BDid::Press;
        }
        if (on(kParamNewPart) && !(fNewPartPrev > 0.5f)) fEngine.newPart(sel);   // the face's + NEW: B's double-tap
        fNewPartPrev = fVal[kParamNewPart];
        if (rising(kParamUndo))       fEngine.undo(sel);
        if (rising(kParamRedo))       fEngine.redo(sel);
        if (rising(kParamClearTrack)) fEngine.clearTrack(sel);
        if (rising(kParamClearAll))   fEngine.clearAll();
        if (rising(kParamStopPlay))
        {
            if (fEngine.transport() == ouro::Transport::Running) stopNow(); else fEngine.restart();
        }
        if (rising(kParamOnOff))
        {
            fEngine.toggleOn(sel);
            request(kParamOn1 + sel, fEngine.isOn(sel) ? 1.0f : 0.0f);
        }

        // The footswitch gestures, counted in samples from the press block.
        // ponytail: timed in whole blocks (<= one block of error); sample-exact if it matters.
        const uint64_t hold = uint64_t(fVal[kParamHoldTime] * 0.001 * getSampleRate());
        const uint64_t window = uint64_t(fVal[kParamDoubleTap] * 0.001 * getSampleRate());
        // B hold: one peel (the newest layer of the pressed track) once Hold Time has passed, unless the part changed.
        // Released before, the press is a tap: the Double-Tap window opens. A double-tap's second press is spent.
        if (on(kParamRec))
        {
            if (!fBHeld) { fBHeld = true; fBHold = 0; fBDone = bSecond; fBTrack = sel; fBPart = fEngine.part(); }
            fBHold += frames;
            if (!fBDone && fBHold >= hold) { fBDone = true; if (fEngine.part() == fBPart) fEngine.peel(fBTrack); }
        }
        else if (fBHeld)
        {
            fBHeld = false;
            if (!fBDone && !fBNoWindow) { fBTapPending = true; fBSinceTap = 0; }
        }
        else if (fBTapPending && (fBSinceTap += frames) >= window) fBTapPending = false;
        // C footswitch (stop/clear): the gesture acts on the track and in the part of its first press; a part change
        // drops it (a second press is then a first press). A press that cancels the track's wait or arm (or a pending
        // restart) does nothing else, stopped or not; a second press within the window then stops (stopped: nothing).
        // While the loops run or a stop finishes, the press turns the track off (a take on it closes first, as B
        // would), a release before Hold Time turns on a track that was off, and Hold Time clears the track and sets it
        // on. On the first recording the press does nothing: a tap aborts it once the Double-Tap window passes, a hold
        // at Hold Time. On an empty track a tap does nothing. A second press within the window after a tap puts back
        // the On the tap turned (as it was before the tap), then stops (a first recording is kept).
        // While stopped the press does nothing. A tap starts playback from the top with only the track on (the other
        // tracks that hold audio go off; on an empty track, nothing); a second press within the window turns every
        // track that holds audio on and starts everything from the top (a restart still waiting for its line is left
        // waiting). Hold Time clears
        // the track and sets it on, twice Hold Time clears everything; the release starts nothing. A tap's restart
        // cancelled before playback starts (B, a C press, Stop/Play, MOD's stop) puts them back too. A hold begun
        // while stopped keeps that meaning if B starts playback mid-hold (two switches at once; accepted).
        const auto turn = [&](int t, bool v) { fEngine.setOn(t, v); request(kParamOn1 + t, v ? 1.0f : 0.0f); };
        const auto remember = [&](uint8_t tracks) {      // the tap turns these: their On as it is now, for putBack
            fCFlipped = tracks; fCWas = 0;
            for (int u = 0; u < 4; ++u) fCWas |= uint8_t(fEngine.isOn(u) << u);
        };
        const auto putBack = [&] {                       // into the first press's part, wherever the song is now
            for (int u = 0; u < 4; ++u)
                if (fCFlipped >> u & 1)
                {
                    const bool v = fCWas >> u & 1;
                    fEngine.setOnIn(fCPart, u, v);
                    if (fEngine.part() == fCPart) request(kParamOn1 + u, v ? 1.0f : 0.0f);
                }
            fCFlipped = 0;
        };
        const bool stoppedNow = fEngine.transport() == ouro::Transport::Stopped;
        // A part change drops the gesture, except a song stop's park (Song on: step 1's part) inside the window of a tap
        // made while the loops ran: the second press then only puts the track back, in the part the tap was made in.
        if (fEngine.part() != fCPart && !(stoppedNow && fTapPending && !fCStopped)) { fTapPending = fCRestart = false; fDone = true; }
        if (fCRestart && !(stoppedNow && fEngine.userWaiting()))   // the tap's restart started, or B, Stop/Play or
        {                                                          // MOD's stop cancelled it (a C press: below)
            fCRestart = false;
            if (stoppedNow) putBack();
        }
        if (on(kParamStopClear))
        {
            if (!fHeld)
            {
                fHeld = true; fHold = 0;
                fBTapPending = false;                    // C between B's presses: B's next press is a first press
                if (fTapPending)                         // a double-tap: a second press is never a first press
                {
                    fTapPending = fCRestart = false; fDone = true;
                    if (!fCStopped) putBack();
                    else                                 // "start all": every track that holds audio, on
                    {
                        fCFlipped = 0;
                        for (int u = 0; u < 4; ++u)
                            if (fEngine.state(u) != ouro::TrackState::Empty && !fEngine.isOn(u)) turn(u, true);
                    }
                    if (!fCStopped) { if (!stoppedNow) stopNow(); }   // stopping already: at once; parked: nothing more
                    else if (!fEngine.userWaiting())     // the tap's restart still waiting: everything starts on the line
                    {
                        if (fEngine.transport() != ouro::Transport::Stopped) fEngine.stop(ouro::StopMode::Instant, 0.0f);
                        fEngine.restart();               // from the top; after a stop, at the park
                    }
                }
                else
                {
                    const ouro::TrackState st = fEngine.state(sel);
                    fCTrack = sel; fCPart = fEngine.part();
                    const bool cancelled = fEngine.cancelWait(sel);   // cancelWait acts
                    if (cancelled && fCRestart) { fCRestart = false; putBack(); }   // the tap's own restart
                    fCFlipped = 0;
                    fCStopped = !cancelled && stoppedNow;
                    fCClears = !cancelled && st != ouro::TrackState::Empty;
                    fCAborts = fCWasOff = fDone = false;
                    if (fCClears && !fCStopped)
                    {
                        if (st == ouro::TrackState::Recording && fEngine.loopLength() == 0) fCAborts = true;
                        else
                        {
                            fEngine.closeTake(sel);
                            if (fEngine.isOn(sel)) { remember(uint8_t(1u << sel)); turn(sel, false); }
                            else fCWasOff = true;   // a take on it too: closed, then on at the release
                        }
                    }
                }
            }
            fHold += frames;
            if (!fDone && fHold >= hold)
            {
                if (fCClears) { fEngine.clearTrack(fCTrack); turn(fCTrack, true); fCClears = false; }
                if (!fCStopped || fHold >= 2 * hold) { fDone = true; if (fCStopped) fEngine.clearAll(); }
            }
        }
        else if (fHeld)
        {
            fHeld = false;
            if (!fDone && fHold < hold)                  // released before Hold Time: a tap
            {
                if (fCWasOff) { remember(uint8_t(1u << fCTrack)); turn(fCTrack, true); }
                else if (fCStopped && fEngine.state(fCTrack) != ouro::TrackState::Empty)
                {
                    uint8_t heard = 0;                   // the tracks that hold audio, fCTrack among them
                    for (int u = 0; u < 4; ++u) if (fEngine.state(u) != ouro::TrackState::Empty) heard |= uint8_t(1u << u);
                    remember(heard);
                    for (int u = 0; u < 4; ++u) if (heard >> u & 1) turn(u, u == fCTrack);
                    if (!fEngine.userWaiting()) fEngine.restart();   // one queued while held (MOD's start) is kept
                    fCRestart = fEngine.userWaiting();
                }
                fTapPending = true; fSinceTap = 0;
            }
        }
        else if (fTapPending && (fSinceTap += frames) >= window)
        {
            fTapPending = false;
            abortTap();
        }

        // Pieces. Save: once no take runs, a snapshot the worker writes while the loops play on (a refusal by the pool
        // cancels it). Load: an Instant stop, then the worker reads the slot (above). A full slot's Save, and a Load
        // losing changes since the last save or load, ask first: the same press within 2 s confirms; a Slot change, the
        // other press or the 2 s passing cancels. The pedalboard's piece loads on the first run, without asking.
        if (fSave == kSettling && fEngine.settled())
        {
            ouro::PieceMeta m;
            if (!fEngine.empty() && fEngine.takeSnapshot(m))   // empty: the take was undone, nothing to save
            {
                const TimePosition::BarBeatTick& b = getTimePosition().bbt;
                m.bpm = on(kParamSync) && b.valid ? float(b.beatsPerMinute) : 0.0f;
                fWorker.startSave(fSaveSlot, m, fEngine.audioRefusals());
                fSaveChanges = fEngine.changes();
                fSave = kWriting;
            }
            else fSave = kNoSave;
        }
        else if (fSave == kWriting)
        {
            fWorker.watch(fEngine.audioRefusals());
            const Result r = fWorker.poll();
            if (r != Result::None)
            {
                fEngine.dropSnapshot();
                fSave = kNoSave;
                if (r != Result::Saved) setStatus(r == Result::DiskFull ? "DISK FULL" : "SAVE ERROR");
                else
                {
                    setStatus("SAVED %d", fSaveSlot, 0, true);
                    request(kParamPiece, float(fSaveSlot));
                    fBaseline = fSaveChanges;
                }
            }
        }
        // The trim knobs: each change's direction and size in clicks (at most 16 a block); the step per click grows with
        // their pace: kTrimStepMs, doubled per kTrimFastClicks clicks within about kTrimWindowMs, up to kTrimMaxAccel.
        // Their saved values mean nothing: the first run takes them as they are.
        {
            const float decay = std::exp(-float(frames) / (kTrimWindowMs * 0.001f * float(getSampleRate())));
            for (int k = 0; k < 2; ++k)
            {
                const uint32_t i = kParamTrimStart + uint32_t(k);
                fTrimRecent[k] *= decay;
                if (fFirst || !changed(i)) continue;
                const float d = fVal[i] - fPrev[i], clicks = std::min(16.0f, std::fabs(std::round(d)));
                if (clicks < 1.0f) continue;
                fTrimRecent[k] += clicks;
                const float a = std::exp2(std::floor(std::max(0.0f, fTrimRecent[k] - 1.0f) / kTrimFastClicks));
                const float accel = a < kTrimMaxAccel ? a : kTrimMaxAccel;   // not std::min: no reference to the constant
                const int32_t step = int32_t(std::lround(clicks * accel * kTrimStepMs * 0.001 * getSampleRate()));
                fEngine.moveTrim(k, d > 0.0f ? step : -step);
            }
        }
        // File: each click steps the entry under it through the list, stopping at either end (so a turn past the end
        // comes back at once). The entry loads once the knob has rested kFileRestMs, into an empty session or over a
        // file still trimmable; otherwise the Trim line says why. Turning it asks for a fresh list when the one held is
        // old. Its value means nothing: the first run takes it as it is (nothing loads at a pedalboard's first run).
        {
            const int count = fWorker.listCount();
            fListAge += frames; fFileRest += frames;
            if (fFileSel > count) fFileSel = fFileDone = count;           // the list shrank: nothing loads by itself
            if (!fFirst && changed(kParamFile))
            {
                const float d = fVal[kParamFile] - fPrev[kParamFile];
                const int clicks = int(std::min(16.0f, std::fabs(std::round(d))));
                if (clicks)
                {
                    fFileSel = std::max(count ? 1 : 0, std::min(count, fFileSel + (d > 0.0f ? clicks : -clicks)));
                    fFileRest = 0; fTrimMsgLeft = 0;
                    if (fListAge > uint64_t(3.0 * getSampleRate())) { fWorker.requestRescan(); fListAge = 0; }
                }
            }
            const int file = fFileSel;
            if (file != fFileDone && fFileRest >= uint64_t(kFileRestMs * 0.001 * getSampleRate()) && fWorker.idle()
                && fSave == kNoSave)
            {
                fFileDone = file;
                if (file == 0) {}                                 // nothing there (the line shows -)
                else if (!fEngine.canImport()) setTrimMsg("CLEAR FIRST", uint64_t(2.0 * getSampleRate()));
                else
                {
                    fLoadGen = fWorker.listGeneration();            // first: the name and the load from one list
                    std::snprintf(fFileName, sizeof fFileName, "%s", fWorker.listName(file - 1));
                    fEngine.stop(ouro::StopMode::Instant);
                    fWorker.startFileLoad(fLoadGen, file);
                    fLoading = fFileLoading = true;
                }
            }
            if (fTrimMsgLeft != kUntilReplaced) fTrimMsgLeft -= std::min<uint64_t>(fTrimMsgLeft, frames);
        }
        if (changed(kParamSlot)) fStatusLeft = 0;   // a status or question is about the slot it names
        const bool save = rising(kParamSave), load = rising(kParamLoad);
        if ((save || load) && fSave == kNoSave && fWorker.idle())   // while a save runs: ignored
        {
            const int slot = num(kParamSlot, 1, 16), asked = fStatusLeft ? fAsk : 0;
            const bool full = fWorker.fullSlots() >> (slot - 1) & 1u;
            fStatusLeft = 0;
            if (load)
            {
                if (!full) setStatus("EMPTY");
                else if (asked != kAskLoad && (fEngine.changes() != fBaseline || !fEngine.settled()) && !fEngine.empty())
                    setStatus("LOAD %d?", slot, kAskLoad);   // a take still running is a change too
                else startLoad(slot);
            }
            else if (!fEngine.empty())          // an empty piece is not saved
            {
                if (full && asked != kAskSave) setStatus("SAVE %d?", slot, kAskSave);
                else { fSave = kSettling; fSaveSlot = slot; }
            }
        }
        else if (fFirst && num(kParamPiece, 0, 16) > 0) startLoad(num(kParamPiece, 1, 16));
        if (fStatusLeft) fStatusLeft -= std::min<uint64_t>(fStatusLeft, frames);

        for (uint32_t i = 0; i < kParamBypass; ++i) fPrev[i] = fVal[i];
        const bool fWasFirst = fFirst;
        fFirst = false;

        if (fWasFirst) fEngine.snapGains();
        fEngine.process(inputs[0], inputs[1], outputs[0], outputs[1], frames);
        renderClick(outputs[2], frames);        // after the engine: an output may share the input's buffer

        // The engine moves Part (the song, Clear All) and Song (a hand on Part turns it off): the ports follow. Part
        // shows the part to play next, a queued one included. After a switch, On 1-4, Volume 1-4, Pan 1-4 and their
        // proxies show the new part's tracks.
        const int next = fEngine.queuedPart() >= 0 ? fEngine.queuedPart() : fEngine.part();
        if (num(kParamPart, 0, ouro::kParts - 1) != next) request(kParamPart, float(next));
        if (on(kParamSong) != fEngine.songOn()) request(kParamSong, fEngine.songOn() ? 1.0f : 0.0f);
        if (fEngine.part() != fPart)
        {
            fPart = fEngine.part();
            for (int t = 0; t < 4; ++t)
            {
                request(kParamOn1 + t, fEngine.isOn(t) ? 1.0f : 0.0f);
                request(kParamVolume1 + t, fEngine.volumeDb(t));
                request(kParamPan1 + t, fEngine.pan(t));
            }
            request(kParamVolume, fEngine.volumeDb(sel));
            request(kParamPan, fEngine.pan(sel));
        }

        // Widgets: blink toggles every 250 ms of audio; slots are redrawn every 960 samples (20 ms at 48 kHz).
        fBlinkAcc += frames;
        const uint32_t blinkPeriod = uint32_t(getSampleRate() * 0.25);
        if (fBlinkAcc >= blinkPeriod) { fBlinkAcc = 0; fBlinkOn = !fBlinkOn; }
        fDrawAcc += frames;
        if (fDrawAcc >= 960) { fDrawAcc %= 960; drawWidgets(); }

        const ouro::Looper::TrimInfo tr = fEngine.trim();
        const double us = 1e6 / getSampleRate();
        const int startUs = int(std::lround((double(tr.start) - (tr.file ? 0.0 : double(tr.defStart))) * us));
        const int endUs = int(std::lround((double(tr.end) - (tr.file ? 0.0 : double(tr.defEnd))) * us));
        fHmi.update({fEngine.state(sel), fEngine.nextAction(sel), fEngine.canRedo(sel), sel, fEngine.isOn(sel),
                     fEngine.transport(), fEngine.armedTrack() == sel, fEngine.userWaiting(sel), fEngine.newPartTrack() >= 0,
                     tr.open, tr.file, startUs, endUs});
        updateFace(frames);
    }

private:
    // The face's outputs: progress at most 30 times a second, the rest every block (the host sends only changes). A
    // load's lent blocks write nothing: the last values stand.
    void updateFace(uint32_t frames)
    {
        const ouro::FaceView f = ouro::faceView(fEngine, fSel);
        fFaceAcc += frames;
        if (fFaceAcc >= uint32_t(getSampleRate() / 30.0))
        {
            fFaceAcc = 0;
            fVal[kParamProgress] = f.progress;
            const uint32_t L = fEngine.loopLength();
            for (int t = 0; t < ouro::kTracks; ++t)   // each lane's playhead: loops into the track; the first take: seconds
            {
                const ouro::TrackState st = fEngine.state(t);
                const double p = st == ouro::TrackState::Empty ? 0.0
                               : L ? double(fEngine.trackPosition(t)) / L
                               : st == ouro::TrackState::Recording ? fEngine.recordedSamples() / getSampleRate() : 0.0;
                fVal[kParamPos1 + t] = float(std::min(4096.0, p));
            }
        }
        fVal[kParamProgressLoops] = float(std::min(4096, f.loops));
        fVal[kParamLooper] = float(f.looper);
        fVal[kParamTakeSecs] = float(std::min(599, f.takeSecs));
        fVal[kParamSongStep] = float(f.songStep);
    }

    // Non-RT, run() not running (activate, sampleRateChanged, the destructor): the worker's job stops, its result is
    // dropped (a load stopped while lent leaves the engine empty), and a save's snapshot goes.
    void haltPieces()
    {
        fWorker.halt();
        if (fEngine.snapshotHeld()) fEngine.dropSnapshot();
        fSave = kNoSave; fLoading = fLent = fFileLoading = false; fStatusLeft = 0;
    }
    // Dropped during a load (R9): the presses, and the ports the load sets from the piece (On, Volume, Pan, Part, Song, the
    // steps, and their proxies). Any other setting (Track, Step, Slot, Dry, Sync, ...) waits for the result.
    static bool droppedDuringLoad(uint32_t i)
    {
        return (i <= kParamPan4 && i != kParamTrack) || i == kParamStopPlay
            || (i >= kParamPart && i <= kParamStep16Repeats && i != kParamStep) || i == kParamSave || i == kParamLoad
            || i == kParamTrimStart || i == kParamTrimEnd;
    }
    void startLoad(int slot)                        // run() lends the engine once stopped and the worker asks
    {
        if (!fWorker.idle()) return;                // no job: nothing would end fLoading
        fEngine.stop(ouro::StopMode::Instant);
        fWorker.startLoad(slot);
        fLoadSlot = slot; fLoading = true;
    }
    void setTrimMsg(const char* m, uint64_t samples) { fTrimMsg = m; fTrimMsgLeft = samples; }
    // The Trim widget's view, w columns wide: the levels cached by the engine's trim revision (redrawn when they or the
    // window change), the loop's edges, the line. While the engine is lent (a load), the last levels and edges stand.
    ouro::TrimView trimView(uint16_t w)
    {
        ouro::TrimView v = {};
        v.loading = fLoading;
        v.line = trimLine();
        if (!fLent)
        {
            const ouro::Looper::TrimInfo t = fEngine.trim();
            const uint32_t rev = fEngine.trimRevision();
            if (rev != fPeakRev || w != fPeakW) { fEngine.trimPeaks(fPeaks, w < kMaxW ? w : kMaxW); fPeakRev = rev; fPeakW = w; }
            fTrimOpen = t.open;
            fStartCol = t.open && t.hi > t.lo ? int(uint64_t(t.start - t.lo) * w / (t.hi - t.lo)) : -1;
            fEndCol = t.open && t.hi > t.lo ? int(std::min<uint64_t>(w - 1, uint64_t(t.end - t.lo) * w / (t.hi - t.lo))) : -1;
            const uint32_t ph = fEngine.trimPlayhead();
            fPlayCol = t.open && t.hi > t.lo && ph >= t.lo && ph < t.hi ? int(uint64_t(ph - t.lo) * w / (t.hi - t.lo)) : -1;
        }
        v.open = fTrimOpen;
        v.cols = fTrimOpen ? fPeaks : nullptr;
        v.startCol = fStartCol; v.endCol = fEndCol; v.playCol = fPlayCol;
        return v;
    }
    // text: a format for n. A question shows 2 s, a transient status (SAVED) 3 s; any other (a failure, seen perhaps only
    // once the user is back on page 2) stays like a loaded piece's: until the next Slot change, Save or Load.
    void setStatus(const char* text, int n = 0, int ask = 0, bool transient = false)
    {
        std::snprintf(fStatus, sizeof fStatus, text, n);
        fStatusLeft = ask || transient ? uint64_t((ask ? 2.0 : 3.0) * getSampleRate()) : kUntilReplaced;
        fAsk = ask;
    }

    ouro::StopMode stopMode() const
    {
        return ouro::StopMode(std::min(2, std::max(0, int(std::lround(fVal[kParamStopMode])))));
    }
    void stopNow(bool mod = false)                  // mod: MOD's transport stopped
    {
        const float fadeMs = fVal[kParamFadeTime] * 1000.0f;
        if (mod) fEngine.modStopped(stopMode(), fadeMs); else fEngine.stop(stopMode(), fadeMs);
    }

    // MOD's grid at this block's start goes to the engine; a play/stop change with a valid grid is an edge, unless
    // init (the first run, or Sync just turned on). BBT fields are read only when valid (DPF: else unset).
    void followMod(bool init, bool click)
    {
        const TimePosition& pos = getTimePosition();
        const TimePosition::BarBeatTick& b = pos.bbt;
        double spb = 0.0, toNext = 0.0;
        if (b.valid)
        {
            const double spBeat = 60.0 / b.beatsPerMinute * getSampleRate();
            spb = b.beatsPerBar * spBeat;
            toNext = (b.beatsPerBar - (b.beat - 1) - b.tick / b.ticksPerBeat) * spBeat;
            if (toNext < 1.0 || toNext > spb - 1.0) toNext = 0.0;   // within a sample of the line: on it
        }
        fEngine.setGrid(b.valid, pos.playing, spb, toNext);
        if (click && b.valid && pos.playing)    // the next beat line from the same position: the click can't drift
        {
            const double spBeat = 60.0 / b.beatsPerMinute * getSampleRate(), into = b.tick / b.ticksPerBeat * spBeat;
            const bool onLine = into < 1.0 || into > spBeat - 1.0;
            fClickBpb = std::max(1, int(std::lround(b.beatsPerBar)));
            fClickBeat = onLine && into < 1.0 ? int(b.beat) : int(b.beat) % fClickBpb + 1;
            fClickAt = onLine ? 0.0 : spBeat - into;
            fClickSpBeat = spBeat;
        }
        if (b.valid && !init && pos.playing != fModPlaying)
        {
            if (pos.playing) fEngine.modStarted(toNext == 0.0); else stopNow(true);
        }
        fModPlaying = pos.playing;
    }

    // The two ticks, 25 ms: a 1000 Hz beat at -6 dB and a 1500 Hz beat 1, decaying, faded to 0 at the end. Non-RT,
    // after fEngine.init().
    void buildTicks(double sr)
    {
        const size_t n = fEngine.enabled() ? size_t(std::lround(0.025 * sr)) : 0;   // a rate it refused: no ticks
        for (int a = 0; a < 2; ++a)
        {
            fTick[a].assign(n, 0.0f);
            const double hz = a ? 1500.0 : 1000.0, amp = a ? 1.0 : 0.5;
            for (size_t i = 0; i < n; ++i)
            {
                const double t = double(i) / sr;
                fTick[a][i] = float(amp * std::sin(2.0 * M_PI * hz * t) * std::exp(-t / 0.006) * (1.0 - double(i) / double(n)));
            }
        }
        fTickPos = kNoTick;
    }

    // The Click output: a tick at each beat line followMod found for this block (fClickAt), a running one carried on.
    void renderClick(float* out, uint32_t frames)
    {
        if (out == nullptr) return;             // not connected (a host may leave a side output off)
        if (fClickAt < 0.0 && fTickPos == kNoTick) { std::fill(out, out + frames, 0.0f); return; }   // a tick finishes
        double at = fClickAt;
        const size_t len = fTick[0].size();
        for (uint32_t i = 0; i < frames; ++i)
        {
            if (at >= 0.0 && double(i) >= at)
            {
                fTickPos = 0; fTickAccent = fClickBeat == 1;
                fClickBeat = fClickBeat % fClickBpb + 1;
                at += fClickSpBeat;
            }
            out[i] = fTickPos < len ? fClickGain * fTick[fTickAccent][fTickPos++] : 0.0f;
            if (fTickPos == len) fTickPos = kNoTick;
        }
    }

    // Renders each shown slot and draws it when the bitmap changed or the handle is new. No allocation: fixed buffers.
    void drawWidgets()
    {
        if (fWidgetDraw == nullptr) return;
        ouro::WidgetView& v = fView;   // while the engine is lent (a load) the last view stands: no engine call
        ouro::SongView& sv = fSongView;
        if (!fLent)
        {
            v = {};
            v.selected = fSel;
            v.transport = fEngine.transport();
            v.waiting = fEngine.userWaiting(fSel);
            for (int t = 0; t < ouro::kTracks; ++t)
            {
                v.state[t] = fEngine.state(t); v.on[t] = fEngine.isOn(t); v.armed[t] = fEngine.armedTrack() == t;
                v.layers[t] = fEngine.layerCount(t);   // the bitmap compare below redraws on a count change
                v.stereo[t] = fEngine.isStereo(t);
            }
            v.loopLength = fEngine.loopLength(); v.position = fEngine.position();
            v.trackLength = fEngine.trackLength(fSel); v.trackPosition = fEngine.trackPosition(fSel);
            v.recordedSamples = fEngine.recordedSamples(); v.sampleRate = fEngine.sampleRate(); v.blinkOn = fBlinkOn;
            v.part = fEngine.part(); v.queuedPart = fEngine.queuedPart();
            v.songStep = fEngine.songStep(); v.songLength = fEngine.songLength(); v.memoryFull = fEngine.memoryFull();
            sv = {};
            for (int i = 0; i < ouro::kSteps; ++i) { sv.part[i] = uint8_t(fEngine.stepPart(i)); sv.repeats[i] = uint8_t(fEngine.stepRepeats(i)); }
            sv.playing = fEngine.songStep(); sv.on = fEngine.songOn();
            sv.edited = std::min(ouro::kSteps, std::max(1, int(std::lround(fVal[kParamStep])))) - 1;
        }
        v.loading = fLoading;

        uint8_t bits[kMaxBytes];
        for (auto& s : fSlots)
        {
            s.drawing.store(true);                       // seq_cst: pairs with widgetHidden's null store + drawing load
            const ALABS_HMI_Widget w = s.handle.load();
            if (w != nullptr)
            {
                const uint16_t sw = s.w.load(std::memory_order_relaxed), sh = s.h.load(std::memory_order_relaxed);
                const uint8_t kind = s.kind.load(std::memory_order_relaxed);
                size_t n;
                if (kind == 3) n = ouro::renderTrimWidget(trimView(sw), sw, sh, bits);
                else if (kind == 2)
                {
                    const int loaded = loadedPiece() - 1;
                    const ouro::PiecesView pv = { uint16_t(fWorker.fullSlots()), std::min(16, std::max(1, int(std::lround(fVal[kParamSlot])))) - 1, loaded, pieceStatus() };
                    n = ouro::renderPiecesWidget(pv, sw, sh, bits);
                }
                else n = kind == 1 ? ouro::renderSongWidget(sv, sw, sh, bits) : ouro::renderLoopWidget(v, sw, sh, bits);
                if (w != s.drawn || std::memcmp(bits, s.last, n) != 0)
                {
                    fWidgetDraw->draw_bitmap(fWidgetDraw->handle, w, 0, 0, sw, sh, bits);
                    std::memcpy(s.last, bits, n);
                }
            }
            s.drawn = w;
            s.drawing.store(false);
        }
    }

    ouro::Looper fEngine;
    ouro::WidgetView fView = {};            // the last loop widget view built (drawWidgets); a load redraws from it
    ouro::SongView fSongView = {};
    ouro::pieces::PieceWorker fWorker{fEngine, ouro::pieces::piecesDir()};   // after fEngine: made after it, gone before
    float fVal[kNumParams] = {};            // current port values
    float fPrev[kParamBypass] = {};         // values as of the last run() (NaN: apply everything)
    int fSel = 0;                           // selected track, 0-3
    int fPart = 0;                          // the engine's part at the last run(): a switch re-requests track ports
    bool fFirst = true;                     // first run after activate(): apply every value, then snap gains
    uint64_t fBHold = 0, fBSinceTap = 0;    // samples rec (B) has been held; since its tap's release
    bool fBHeld = false, fBDone = false, fBNoWindow = false;   // fBNoWindow: the press closed a first recording
    bool fBTapPending = false;              // B's tap was released: the Double-Tap window runs
    enum class BDid : uint8_t { Nothing, Started, Press };   // B's tap: nothing to undo, a start from stopped, a press
    BDid fBDid = BDid::Nothing;                              // while running (its second press undoes what landed)
    ouro::TrackState fBWas = ouro::TrackState::Empty;        // the tap's track before it
    int fBTrack = 0, fBPart = 0;
    uint64_t fHold = 0, fSinceTap = 0;      // samples stop_clear (C) has been held; since the tap's release
    bool fHeld = false;                     // C is down
    bool fDone = false;                     // the press is spent: no hold or release action
    bool fTapPending = false;               // a tap was released: the Double-Tap window runs
    bool fCStopped = false;                 // the first press came while stopped (and cancelled nothing)
    bool fCClears = false;                  // Hold Time clears fCTrack (not: a wait or arm cancelled, an empty track)
    bool fCWasOff = false;                  // fCTrack held audio and was off: the tap turns it on at the release
    bool fCAborts = false;                  // the press came on the first recording: the tap aborts it
    uint8_t fCFlipped = 0;                  // the tracks whose On the tap turned (bit t): a double-tap puts them back
    uint8_t fCWas = 0;                      // every track's On (bit t) as it was before the tap turned them
    bool fCRestart = false;                 // a stopped tap's restart waits: cancelled while stopped, fCFlipped back
    int fCTrack = 0, fCPart = 0;            // the first press's track and part
    bool fModPlaying = false;               // MOD's transport as of the last run() with Sync on
    static constexpr size_t kNoTick = SIZE_MAX;
    std::vector<float> fTick[2];            // the beat's tick and beat 1's (buildTicks)
    size_t fTickPos = kNoTick;              // the running tick's next sample, kNoTick: none
    bool fTickAccent = false;
    double fClickAt = -1.0, fClickSpBeat = 0.0;   // this block's next beat line (< 0: none) and the beat's samples
    int fClickBeat = 1, fClickBpb = 4;      // the next beat line's beat (1 = accented) and the beats in a bar
    float fClickGain = 1.0f;
    float fDryGain = 0.0f;                  // the level last given to the engine; a load's lent blocks use it

    // Saved pieces (run()).
    using Result = ouro::pieces::PieceWorker::Result;
    enum { kNoSave, kSettling, kWriting };  // fSave: none, waiting for every take to close, the worker writing
    enum { kAskSave = 1, kAskLoad };        // fAsk: the status asks to confirm a Save or a Load (0: no question)
    static constexpr uint64_t kUntilReplaced = UINT64_MAX;
    int fSave = kNoSave, fSaveSlot = 0, fLoadSlot = 0, fAsk = 0;
    bool fLoading = false, fLent = false;   // a load from its start to its result; the engine lent to the worker
    uint32_t fBaseline = 0, fSaveChanges = 0;   // changes() as of the last save or load; at the save's snapshot
    uint64_t fStatusLeft = 0;               // samples the status still shows; 0: the selected slot's
    mutable char fStatus[24] = {};          // pieceStatus() writes the live ones here

    // Trimming and files (run()). The trim knobs' speed curve: tune these on the Dwarf.
    static constexpr float kTrimStepMs = 1.0f, kTrimFastClicks = 2.0f, kTrimWindowMs = 250.0f, kTrimMaxAccel = 512.0f;
    static constexpr double kFileRestMs = 500.0;   // File acts once it has rested this long
    float fTrimRecent[2] = {0.0f, 0.0f};    // Start's and End's recent clicks (decaying over about kTrimWindowMs)
    int fFileDone = 0;                      // the entry last acted on (-1: none)
    int fFileSel = 0;                       // the entry under File: 1..listCount(), 0: none
    uint32_t fLoadGen = 0;                  // the list generation a file load started from
    uint64_t fFileRest = 0, fListAge = 0;   // samples since File moved; since the list was last asked for
    bool fFileLoading = false;              // the load running is a file's
    char fFileName[64] = {};                // the file loading or loaded
    const char* fTrimMsg = "";              // a status on the Trim line, for fTrimMsgLeft samples (kUntilReplaced: until File moves)
    uint64_t fTrimMsgLeft = 0;
    mutable char fTrimText[32] = {};        // trimLine() writes the live ones here
    uint8_t fPeaks[128] = {};               // the Trim widget's levels (trimView), kMaxW columns
    uint32_t fPeakRev = UINT32_MAX;
    uint16_t fPeakW = 0;
    int fStartCol = -1, fEndCol = -1, fPlayCol = -1;
    bool fTrimOpen = false;

    ouro::HmiBridge fHmi;                           // labels and LEDs; inert without the host's HMI
    const ALABS_HMI_WidgetDraw* fWidgetDraw = nullptr;  // null: host can't show widgets

    static constexpr uint16_t kMaxW = 128, kMaxH = 64;
    static constexpr size_t kMaxBytes = (kMaxW / 8) * kMaxH;   // 1024

    // One shown widget; handle is null while the slot is free.
    struct WidgetSlot {
        std::atomic<ALABS_HMI_Widget> handle{nullptr};
        std::atomic<uint16_t> w{0}, h{0};
        std::atomic<uint8_t> kind{0};       // 0 loop, 1 song, 2 pieces, 3 trim; written before the handle is published
        std::atomic<bool> drawing{false};   // run() is between loading the handle and finishing draw_bitmap
        ALABS_HMI_Widget drawn = nullptr;   // run() only: the handle last drawn (new handle = redraw all)
        uint8_t last[kMaxBytes] = {};       // run() only: the last bitmap drawn
    } fSlots[4];
    uint32_t fDrawAcc = 0, fBlinkAcc = 0;   // samples since the last widget redraw / blink toggle
    uint32_t fFaceAcc = 0;                  // samples since the progress output last moved
    float fNewPartPrev = 0.0f;              // new_part as of the last run (fPrev stops at Bypass)
    // The face's frame (writeFaceEvents): the LV2 forge and URIDs (0: no URID map), the frame itself, and what the last
    // send saw.
    LV2_Atom_Forge fForge = {};
    LV2_URID fUridSet = 0, fUridProperty = 0, fUridValue = 0, fUridFace = 0;
    int32_t fFrame[ouro::kFaceFrameCap] = {};
    uint32_t fFaceSince = UINT32_MAX;       // samples since the last frame
    uint32_t fFaceChanges = 0;
    int fFacePart = -1;
    uint32_t fFacePass = 0;
    bool fBlinkOn = false;

    DISTRHO_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MentalLooperPlugin)
};

END_NAMESPACE_DISTRHO
