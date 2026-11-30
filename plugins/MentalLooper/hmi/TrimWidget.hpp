#pragma once
// The Trim widget (aLabs HMI, symbol "trim"): the first loop's raw take, its loop window and a line of text, for
// trimming on the Dwarf (trim design, "The screen"). Pure drawing, audio thread: no allocation.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "Font.hpp"

namespace ouro {

struct TrimView {
    bool open, loading;        // the trim is open; a file loads
    const uint8_t* cols;       // one level per column, 0..255 (Looper::trimPeaks); null: none
    int startCol, endCol;      // the loop's edges in columns (-1: none)
    const char* line;          // the name or TAKE and the length, or a status
};

// Mono1, w x h. The waveform takes rows 0 to h - 10 (37 rows: 0-27): each column a symmetric bar around the middle,
// solid inside [startCol, endCol] and every other pixel outside; a full-height mark at each edge. The line is the
// bottom 7 rows (30-36). Under 16 rows: the line only.
inline size_t renderTrimWidget(const TrimView& v, uint16_t w, uint16_t h, uint8_t* bits)
{
    const size_t n = size_t((w + 7) / 8) * h;
    std::memset(bits, 0, n);
    const int wave = h >= 16 ? h - 9 : 0, mid = wave / 2;
    if (wave > 0 && v.cols != nullptr)
        for (int x = 0; x < w; ++x)
        {
            const int a = v.cols[x] * mid / 255;
            const bool in = x >= v.startCol && x <= v.endCol;
            for (int y = mid - a; y < mid + a && y < wave; ++y)
                if (in || ((x + y) & 1) == 0) setPixel(bits, w, x, y);
        }
    if (wave > 0)
        for (const int c : {v.startCol, v.endCol})
            if (c >= 0 && c < w) for (int y = 0; y < wave; ++y) setPixel(bits, w, c, y);
    if (v.line != nullptr) drawText(bits, w, 0, h - 7, v.line);
    return n;
}

}  // namespace ouro
