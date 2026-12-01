#include "pieces/AudioFile.hpp"
#include "pieces/FileList.hpp"
#include "signals.hpp"
#include "test_util.hpp"
#include "wav_writer.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Reading users' WAV files, resampling them, and listing them (trim design: "Loading a file").
using namespace ouro::pieces;

static std::string tmpDir() {
    char t[] = "build/tests/audiofileXXXXXX"; mkdir("build", 0777); mkdir("build/tests", 0777);
    return mkdtemp(t) ? std::string(t) : std::string();
}
static std::vector<float> readAll(WavDecoder& w) {
    std::vector<float> out; float b[333]; uint32_t n;
    while ((n = w.read(b, 333)) > 0) out.insert(out.end(), b, b + n);
    return out;
}
static double sineAt(uint32_t f, uint32_t rate) { return 0.5 * std::sin(2.0 * M_PI * 1000.0 * f / rate); }

static void readsEveryFormatToTheSameSamples() {
    const std::string dir = tmpDir();
    struct F { int tag, bits; bool ext; double tol; } fs[] = {
        {kPcm, 8, false, 1.0 / 128}, {kPcm, 16, false, 1.0 / 32768}, {kPcm, 24, false, 1.0 / 8388608},
        {kPcm, 32, false, 1e-7}, {kFloat, 32, false, 1e-7}, {kFloat, 64, false, 1e-7},
        {kPcm, 24, true, 1.0 / 8388608}, {kFloat, 32, true, 1e-7} };
    for (const F& f : fs) {
        const std::string p = dir + "/x.wav";
        writeTestWav(p, f.tag, f.bits, 1, 48000, 4800, [](uint32_t i, int) { return sineAt(i, 48000); }, WavOpts{f.ext});
        WavDecoder w; CHECK(w.open(p) && w.rate() == 48000 && w.channels() == 1 && w.frames() == 4800);
        const auto got = readAll(w);
        double worst = 0; for (uint32_t i = 0; i < got.size(); ++i) worst = std::max(worst, std::fabs(got[i] - sineAt(i, 48000)));
        CHECK(got.size() == 4800 && worst <= f.tol * 1.01);
    }
    {   // stereo: averaged to mono
        const std::string p = dir + "/s.wav";
        writeTestWav(p, kPcm, 16, 2, 44100, 1000, [](uint32_t i, int c) { return c ? -sineAt(i, 44100) : sineAt(i, 44100); });
        WavDecoder w; CHECK(w.open(p) && w.channels() == 2 && peak(readAll(w)) < 1e-4f);
        writeTestWav(p, kPcm, 16, 2, 44100, 1000, [](uint32_t i, int) { return sineAt(i, 44100); });
        WavDecoder v; CHECK(v.open(p)); const auto got = readAll(v);
        double worst = 0; for (uint32_t i = 0; i < got.size(); ++i) worst = std::max(worst, std::fabs(got[i] - sineAt(i, 44100)));
        CHECK(got.size() == 1000 && worst < 1e-4);
    }
}
static void streamedDataSizeReadsToEof() {            // Review Focus 1
    const std::string dir = tmpDir(), p = dir + "/st.wav";
    for (int64_t size : {int64_t(0xFFFFFFFF), int64_t(0)}) {
        writeTestWav(p, kPcm, 16, 1, 48000, 1000, [](uint32_t i, int) { return sineAt(i, 48000); }, WavOpts{false, true, size});
        WavDecoder w; CHECK(w.open(p) && w.frames() == 0);
        CHECK(readAll(w).size() == 1000);
    }
}
static void junkAndTruncatedFilesFailCleanly() {
    const std::string dir = tmpDir(), p = dir + "/j.wav";
    FILE* f = fopen(p.c_str(), "wb"); fputs("not a wav at all, just text", f); fclose(f);
    WavDecoder a; CHECK(!a.open(p));
    f = fopen(p.c_str(), "wb"); fwrite("RIFF\x04\x00\x00\x00WAVE", 1, 12, f); fclose(f);   // no fmt, no data
    WavDecoder b; CHECK(!b.open(p));
    writeTestWav(p, 2, 4, 1, 48000, 100, [](uint32_t, int) { return 0.0; });             // tag 2: ADPCM
    WavDecoder c; CHECK(!c.open(p));
    writeTestWav(p, kPcm, 16, 1, 48000, 1000, [](uint32_t i, int) { return sineAt(i, 48000); });
    truncate(p.c_str(), 44 + 2 * 600 + 1);                                                // cut mid-sample
    WavDecoder d; CHECK(d.open(p)); CHECK(readAll(d).size() == 600);
    WavDecoder e; CHECK(!e.open(dir + "/missing.wav"));
}
static void resamples44100To48000Cleanly() {
    std::vector<float> in(88200);
    for (uint32_t i = 0; i < in.size(); ++i) in[i] = float(sineAt(i, 44100));
    Resampler r; r.reset(44100, 48000);
    std::vector<float> out, buf(4096);
    for (size_t i = 0; i < in.size(); i += 1000) {
        const uint32_t n = uint32_t(std::min<size_t>(1000, in.size() - i));
        uint32_t k = r.process(in.data() + i, n, buf.data(), uint32_t(buf.size()));
        out.insert(out.end(), buf.begin(), buf.begin() + k);
    }
    const uint32_t k = r.flush(buf.data(), uint32_t(buf.size())); out.insert(out.end(), buf.begin(), buf.begin() + k);
    CHECK(out.size() + 64 >= 96000 && out.size() <= 96000 + 64);
    double worst = 0, e1 = 0, e2 = 0;
    for (uint32_t i = 24000; i < 72000; ++i) {
        const double want = sineAt(i, 48000);
        worst = std::max(worst, std::fabs(out[i] - want)); e1 += want * want; e2 += double(out[i]) * out[i];
    }
    CHECK(worst < 1e-3 && std::fabs(10.0 * std::log10(e2 / e1)) < 0.1);
    Resampler same; same.reset(48000, 48000);
    CHECK(same.process(in.data(), 500, buf.data(), 4096) == 500 && buf[123] == in[123] && same.flush(buf.data(), 4096) == 0);
}
static void listSkipsTheSlotsAndSorts() {
    const std::string root = tmpDir();
    mkdir((root + "/B").c_str(), 0777); mkdir((root + "/Mental Looper").c_str(), 0777);
    mkdir((root + "/Mental Looper/01").c_str(), 0777);
    for (const char* n : {"/a.WAV", "/B/c.wav", "/b.txt", "/Mental Looper/01/A1.wav"}) {
        FILE* f = fopen((root + n).c_str(), "wb"); fputs("x", f); fclose(f);
    }
    const auto got = scanAudioFiles(root, root + "/Mental Looper");
    CHECK(got.size() == 2 && got[0] == root + "/a.WAV" && got[1] == root + "/B/c.wav");
    CHECK(scanAudioFiles(root + "/nowhere", "").empty());
}

// Final review 3: absurd headers are refused before anything is sized from them.
static void absurdHeadersAreRefused() {
    const std::string dir = tmpDir(), p = dir + "/odd.wav";
    writeTestWav(p, kPcm, 16, 1, 1, 100, [](uint32_t, int) { return 0.0; });            // 1 Hz
    WavDecoder a; CHECK(!a.open(p));
    writeTestWav(p, kFloat, 64, 64, 48000, 10, [](uint32_t, int) { return 0.0; });      // 64 channels
    WavDecoder b; CHECK(!b.open(p));
}
static void read2SplitsTheChannels() {
    const std::string dir = tmpDir();
    writeTestWav(dir + "/s.wav", kPcm, 16, 2, 48000, 1000, [](uint32_t f, int c) { return c ? -0.25 : 0.5 * (f % 2); });
    writeTestWav(dir + "/m.wav", kPcm, 16, 1, 48000, 1000, [](uint32_t f, int) { return 0.5 * (f % 2); });
    writeTestWav(dir + "/q.wav", kPcm, 16, 4, 48000, 1000, [](uint32_t, int c) { return 0.125 * c; });
    float l[1000], r[1000];
    WavDecoder s; CHECK(s.open(dir + "/s.wav") && s.read2(l, r, 1000) == 1000);
    CHECK(l[1] == 0.5f && l[2] == 0.0f && r[1] == -0.25f && r[2] == -0.25f);
    WavDecoder m; CHECK(m.open(dir + "/m.wav") && m.read2(l, r, 1000) == 1000);
    CHECK(l[1] == 0.5f && std::memcmp(l, r, sizeof l) == 0);
    WavDecoder q; CHECK(q.open(dir + "/q.wav") && q.read2(l, r, 1000) == 1000);
    CHECK(std::fabs(l[7] - 0.1875f) < 1e-4f && l[7] == r[7]);   // (0 + 0.125 + 0.25 + 0.375) / 4
}

int main() {
    readsEveryFormatToTheSameSamples(); streamedDataSizeReadsToEof(); junkAndTruncatedFilesFailCleanly();
    resamples44100To48000Cleanly(); listSkipsTheSlotsAndSorts(); absurdHeadersAreRefused(); read2SplitsTheChannels();
    REPORT();
}
