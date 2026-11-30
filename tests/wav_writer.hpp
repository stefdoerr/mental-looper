#pragma once
// Test WAV files: any format the decoder reads (tests/test_audiofile.cpp, tests/test_worker.cpp).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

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
