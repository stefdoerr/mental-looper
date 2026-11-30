#include "pieces/AudioFile.hpp"
#include "pieces/FileList.hpp"
#include "signals.hpp"
#include "test_util.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Reading users' WAV files, resampling them, and listing them (trim design: "Loading a file").
using namespace ouro::pieces;

enum { kPcm = 1, kFloat = 3, kExt = 0xFFFE };
struct WavOpts {
    bool extensible = false;      // fmt tag 0xFFFE, the subformat GUID carries the real tag
    bool listFirst = false;       // an odd-sized LIST chunk before fmt
    int64_t dataSize = -1;        // the data chunk's size field (-1: the real size)
};
static void le(std::string& s, uint64_t v, int n) { for (int i = 0; i < n; ++i) s += char(v >> (8 * i)); }
// frames x channels samples, sample (f, c) = gen(f, c) in [-1, 1).
template <class G> static void writeTestWav(const std::string& path, int tag, int bits, int ch, uint32_t rate,
                                            uint32_t frames, G gen, WavOpts o = {}) {
    std::string d;
    for (uint32_t f = 0; f < frames; ++f)
        for (int c = 0; c < ch; ++c) {
            const double v = gen(f, c);
            if (tag == kFloat && bits == 32) { float x = float(v); uint32_t u; memcpy(&u, &x, 4); le(d, u, 4); }
            else if (tag == kFloat) { double x = v; uint64_t u; memcpy(&u, &x, 8); le(d, u, 8); }
            else if (bits == 8) d += char(uint8_t(std::lround(v * 128.0) + 128));
            else le(d, uint64_t(int64_t(std::llround(v * double(1LL << (bits - 1))))), bits / 8);
        }
    std::string fmt;
    le(fmt, o.extensible ? kExt : tag, 2); le(fmt, ch, 2); le(fmt, rate, 4);
    le(fmt, rate * ch * bits / 8, 4); le(fmt, ch * bits / 8, 2); le(fmt, bits, 2);
    if (o.extensible) {
        le(fmt, 22, 2); le(fmt, bits, 2); le(fmt, 0, 4);
        le(fmt, tag, 2); fmt += std::string("\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14);
    }
    std::string s = "RIFF"; le(s, 0, 4); s += "WAVE";
    if (o.listFirst) { s += "LIST"; le(s, 5, 4); s += "abcde"; s += '\0'; }
    s += "fmt "; le(s, fmt.size(), 4); s += fmt;
    s += "data"; le(s, o.dataSize < 0 ? d.size() : uint64_t(o.dataSize), 4); s += d;
    const uint32_t riff = uint32_t(s.size() - 8); for (int i = 0; i < 4; ++i) s[4 + i] = char(riff >> (8 * i));
    FILE* f = fopen(path.c_str(), "wb"); fwrite(s.data(), 1, s.size(), f); fclose(f);
}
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

int main() {
    readsEveryFormatToTheSameSamples(); streamedDataSizeReadsToEof(); junkAndTruncatedFilesFailCleanly();
    resamples44100To48000Cleanly(); listSkipsTheSlotsAndSorts();
    REPORT();
}
