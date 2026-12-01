#pragma once
// Users' audio files for loading into an empty session (trim design, "Loading a file"): any common WAV read as stereo or
// float, and a resampler to the session's rate. Worker thread only (file I/O, allocation). POSIX; on Windows open()
// fails, as for saved pieces.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ouro { namespace pieces {

// A RIFF/WAVE file: PCM 8 (unsigned), 16, 24 or 32 bit, or IEEE float 32 or 64 bit, also as WAVE_FORMAT_EXTENSIBLE;
// any number of channels: read() averages them to mono; read2() gives left and right (mono: the same on both; more
// than two: the average on both). Chunks before and between are skipped (word-aligned). A data size of 0
// or 0xFFFFFFFF (a file written as a stream) or past the file's end reads to the end; a last partial frame is dropped.
class WavDecoder {
public:
    WavDecoder() {}
    WavDecoder(const WavDecoder&) = delete;
    WavDecoder& operator=(const WavDecoder&) = delete;
    ~WavDecoder() { close(); }

    bool open(const std::string& path) {
        close();
#ifdef _WIN32
        (void)path; return false;
#else
        fd_ = ::open(path.c_str(), O_RDONLY);
        struct stat st;
        unsigned char h[12];
        if (fd_ < 0 || fstat(fd_, &st) != 0 || !readAll(h, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
            return fail();
        bool fmt = false;
        for (;;) {
            unsigned char c[8];
            if (!readAll(c, 8)) return fail();                    // the end before a data chunk
            const uint32_t size = get32(c + 4);
            const off_t at = lseek(fd_, 0, SEEK_CUR);
            if (!memcmp(c, "fmt ", 4)) {
                unsigned char f[40] = {};
                if (size < 16 || !readAll(f, std::min<uint32_t>(size, 40))) return fail();
                tag_ = get16(f); ch_ = get16(f + 2); rate_ = get32(f + 4); bits_ = get16(f + 14);
                if (tag_ == 0xFFFE && size >= 40) tag_ = get16(f + 24);   // the subformat GUID's first two bytes
                fmt = true;
            } else if (!memcmp(c, "data", 4)) {
                if (!fmt || ch_ == 0 || ch_ > 32 || rate_ < 1000 || rate_ > 768000) return fail();   // nothing absurd sizes a buffer
                if (!(tag_ == 1 && (bits_ == 8 || bits_ == 16 || bits_ == 24 || bits_ == 32)) &&
                    !(tag_ == 3 && (bits_ == 32 || bits_ == 64))) return fail();
                block_ = ch_ * (bits_ / 8);
                const uint64_t rest = at >= 0 && uint64_t(st.st_size) > uint64_t(at) ? uint64_t(st.st_size) - uint64_t(at) : 0;
                const bool streamed = size == 0 || size == 0xFFFFFFFFu;
                left_ = streamed ? UINT64_MAX : std::min<uint64_t>(size, rest);
                frames_ = streamed ? 0 : left_ / block_;
                return true;
            }
            if (at < 0 || lseek(fd_, at + off_t(size) + (size & 1), SEEK_SET) < 0) return fail();
        }
#endif
    }
    uint32_t rate() const { return rate_; }
    uint32_t channels() const { return ch_; }
    uint64_t frames() const { return frames_; }   // 0 while unknown (streamed): read to the end

    uint32_t read(float* mono, uint32_t n) {      // frames read (the channels averaged); 0 at the end
        const uint32_t frames = fill(n);
        const float k = ch_ ? 1.0f / float(ch_) : 0.0f;
        const unsigned char* p = buf_.data();
        for (uint32_t i = 0; i < frames; ++i) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < ch_; ++c, p += bits_ / 8) sum += sample(p);
            mono[i] = sum * k;
        }
        return frames;
    }
    uint32_t read2(float* l, float* r, uint32_t n) {   // frames read; 0 at the end
        if (ch_ != 2) { const uint32_t k = read(l, n); std::copy(l, l + k, r); return k; }
        const uint32_t frames = fill(n), b = bits_ / 8;
        const unsigned char* p = buf_.data();
        for (uint32_t i = 0; i < frames; ++i, p += 2 * b) { l[i] = sample(p); r[i] = sample(p + b); }
        return frames;
    }

private:
    uint32_t fill(uint32_t n) {                   // up to n frames' bytes into buf_; frames there
#ifdef _WIN32
        (void)n; return 0;
#else
        if (fd_ < 0 || !n) return 0;
        uint64_t want = uint64_t(n) * block_;
        if (left_ != UINT64_MAX) want = std::min(want, left_);
        buf_.resize(size_t(want));
        size_t got = 0;
        while (got < want) {
            const ssize_t r = ::read(fd_, buf_.data() + got, size_t(want - got));
            if (r <= 0) break;
            got += size_t(r);
        }
        const uint32_t frames = uint32_t(got / block_);
        if (left_ != UINT64_MAX) left_ -= got;
        if (got < want) left_ = 0;                             // the file's end
        return frames;
#endif
    }

    float sample(const unsigned char* p) const {
        if (tag_ == 3) {
            if (bits_ == 32) { float f; uint32_t u = get32(p); memcpy(&f, &u, 4); return f; }
            double d; uint64_t u = uint64_t(get32(p)) | uint64_t(get32(p + 4)) << 32; memcpy(&d, &u, 8); return float(d);
        }
        switch (bits_) {
        case 8:  return float(int(p[0]) - 128) / 128.0f;
        case 16: return float(int16_t(get16(p))) / 32768.0f;
        case 24: return float(int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) >> 8) / 8388608.0f;
        default: return float(double(int32_t(get32(p))) / 2147483648.0);
        }
    }
    static uint32_t get16(const unsigned char* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
    static uint32_t get32(const unsigned char* p) { return get16(p) | get16(p + 2) << 16; }
#ifndef _WIN32
    bool readAll(unsigned char* b, size_t n) {
        for (size_t got = 0; got < n;) {
            const ssize_t r = ::read(fd_, b + got, n - got);
            if (r <= 0) return false;
            got += size_t(r);
        }
        return true;
    }
#endif
    bool fail() { close(); return false; }
    void close() {
#ifndef _WIN32
        if (fd_ >= 0) ::close(fd_);
#endif
        fd_ = -1; rate_ = ch_ = bits_ = block_ = 0; tag_ = 0; frames_ = left_ = 0;
    }
    int fd_ = -1;
    uint32_t rate_ = 0, ch_ = 0, bits_ = 0, block_ = 0, tag_ = 0;
    uint64_t frames_ = 0, left_ = 0;               // left_: data bytes still to read (UINT64_MAX: to the end)
    std::vector<unsigned char> buf_;
};

// Streaming sample-rate conversion: a 32-tap Blackman-windowed sinc, its cut-off at the lower Nyquist, from a table of
// 512 phases (linearly interpolated), each normalised to unity gain. Equal rates copy. process() takes all n inputs
// and writes what it can into out (cap: at least n * out / in + 2); flush() ends the stream.
class Resampler {
public:
    void reset(uint32_t inRate, uint32_t outRate) {
        same_ = inRate == outRate;
        step_ = double(inRate) / double(outRate);
        in_ = out_ = 0;
        buf_.assign(kHalf - 1, 0.0f);                              // so the first output sits on the first input
        t_ = double(kHalf - 1);
        if (same_) return;
        const double fc = std::min(1.0, double(outRate) / double(inRate));
        kernel_.assign(size_t(kPhases + 1) * kTaps, 0.0f);
        for (int p = 0; p <= kPhases; ++p) {
            double sum = 0.0;
            float* k = &kernel_[size_t(p) * kTaps];
            for (int j = 0; j < kTaps; ++j) {
                const double x = double(j - (kHalf - 1)) - double(p) / kPhases, u = x / kHalf;
                const double s = x == 0.0 ? 1.0 : std::sin(M_PI * fc * x) / (M_PI * fc * x);
                const double w = std::fabs(u) >= 1.0 ? 0.0 : 0.42 + 0.5 * std::cos(M_PI * u) + 0.08 * std::cos(2.0 * M_PI * u);
                k[j] = float(fc * s * w); sum += k[j];
            }
            for (int j = 0; j < kTaps; ++j) k[j] = float(k[j] / sum);
        }
    }
    uint32_t process(const float* in, uint32_t n, float* out, uint32_t cap) {
        if (same_) { const uint32_t k = std::min(n, cap); std::copy(in, in + k, out); return k; }
        buf_.insert(buf_.end(), in, in + n);
        in_ += n;
        return run(out, cap, false);
    }
    uint32_t flush(float* out, uint32_t cap) {
        if (same_) return 0;
        buf_.insert(buf_.end(), size_t(kHalf), 0.0f);              // the last inputs' right-hand taps
        return run(out, cap, true);
    }

private:
    static constexpr int kHalf = 16, kTaps = 2 * kHalf, kPhases = 512;
    uint32_t run(float* out, uint32_t cap, bool last) {
        const uint64_t total = uint64_t(std::ceil(double(in_) / step_));   // outputs the whole input gives
        uint32_t w = 0;
        for (; w < cap && (!last || out_ < total); ++w, ++out_) {
            const size_t c = size_t(t_);
            if (c + kHalf >= buf_.size()) break;                     // its taps are not all in yet
            const double ph = (t_ - double(c)) * kPhases;
            const int p = std::min(int(ph), kPhases - 1);
            const float a = float(ph - p);
            const float* k0 = &kernel_[size_t(p) * kTaps];
            const float* k1 = k0 + kTaps;
            const float* x = &buf_[c - (kHalf - 1)];
            float y = 0.0f;
            for (int j = 0; j < kTaps; ++j) y += x[j] * (k0[j] + a * (k1[j] - k0[j]));
            out[w] = y;
            t_ += step_;
        }
        const size_t drop = std::min(buf_.size(), size_t(t_) > size_t(kHalf - 1) ? size_t(t_) - (kHalf - 1) : 0);
        buf_.erase(buf_.begin(), buf_.begin() + drop);
        t_ -= double(drop);
        return w;
    }
    bool same_ = true;
    double step_ = 1.0, t_ = 0.0;      // inputs per output; the next output's position in buf_
    uint64_t in_ = 0, out_ = 0;        // inputs taken, outputs given
    std::vector<float> buf_, kernel_;
};

} }
