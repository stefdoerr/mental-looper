#pragma once
#include "BlockPool.hpp"
#include <algorithm>
#include <utility>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ouro {

// A track's audio, cap samples long, in pool blocks (kind Audio) taken on the first write: unwritten samples read 0.
// A copy (shareFrom) shares the blocks; a write copies a shared block first. init() is the only allocating call
// (non-RT); everything else is RT-safe. The pool owns the blocks: clear() hands them back before the pool goes.
class TrackBuf {
public:
    TrackBuf() = default;
    TrackBuf(const TrackBuf&) = delete;
    TrackBuf& operator=(const TrackBuf&) = delete;
    ~TrackBuf() { std::free(tab_); }

    // A block table for cap samples, no audio. Never while it holds blocks (clear() first): their references would leak.
    bool init(uint32_t cap) {
        assert(std::none_of(tab_, tab_ + n_, [](int32_t b) { return b >= 0; }));
        std::free(tab_);
        cap_ = cap;
        lo_ = kInv;
        hi_ = 0;
        n_ = cap / kB + (cap % kB != 0);
        tab_ = static_cast<int32_t*>(std::malloc(size_t(n_) * sizeof(int32_t)));
        if (!tab_) n_ = 0;
        std::fill(tab_, tab_ + n_, -1);
        return tab_ != nullptr;
    }

    // The origin: index i is raw position origin + i (a trimmed first loop starts inside its raw take). get, at and
    // zero take indices; raw and rawAt take raw positions.
    void setOrigin(uint32_t o) { org_ = o; lo_ = kInv; }
    uint32_t origin() const { return org_; }

    // Per sample for every playhead (the Dwarf's in-order core feels each step): the block last read is kept as the
    // index its first sample serves (lo_, modulo 2^32: a block before the origin wraps), looked up again only in another
    // block or after the table changed. The origin costs nothing here: only seek() uses it. Single-threaded.
    float get(const BlockPool& p, uint32_t i) const {
        uint32_t m = i - lo_;
        if (m >= kB) { seek(p, (i + org_) / kB); m = i - lo_; }
        return rp_[m];
    }
    // The largest |sample| over indices [i, i + n), straight from the blocks (no get() cache moved).
    float peak(const BlockPool& p, uint32_t i, uint32_t n) const {
        float m = 0.0f;
        for (uint32_t r = i + org_; n;) {
            const uint32_t k = std::min(n, kB - r % kB), b = r / kB;
            if (b < n_ && tab_[b] >= 0)
                for (const float *s = p.data(tab_[b]) + r % kB, *e = s + k; s < e; ++s) m = std::max(m, std::fabs(*s));
            r += k; n -= k;
        }
        return m;
    }
    float raw(const BlockPool& p, uint32_t r) const { return get(p, r - org_); }   // modulo 2^32, as lo_

    // Sample i, writable: its block is taken (zeroed) or unshared first. nullptr if the pool refuses.
    float* at(BlockPool& p, uint32_t i) { return rawAt(p, i + org_); }
    // soft: a new block only while the pool keeps its margin free (BlockPool::allocSoft), refused quietly otherwise.
    float* rawAt(BlockPool& p, uint32_t r, bool soft = false) {
        const int32_t b = tab_[r / kB];
        return b >= 0 && !p.shared(b) ? p.data(b) + r % kB : take(p, r, soft);
    }
    uint32_t capacity() const { return n_ * kB; }   // raw positions
    void retag(BlockPool& p, BlockPool::Kind k) { for (uint32_t i = 0; i < hi_; ++i) if (tab_[i] >= 0) p.setKind(tab_[i], k); }
    bool blocks() const { for (uint32_t k = 0; k < hi_; ++k) if (tab_[k] >= 0) return true; return false; }

    // Exchanges the whole contents (blocks, origin) with o: no allocation.
    void swapWith(TrackBuf& o) {
        std::swap(tab_, o.tab_); std::swap(n_, o.n_); std::swap(cap_, o.cap_); std::swap(hi_, o.hi_);
        std::swap(org_, o.org_);
        lo_ = o.lo_ = kInv;
    }

    // [from, to) reads 0: whole blocks go back to the pool (the last one ends at cap), parts of one are written.
    // A shared block's part takes a copy to write. Reached only past a copied track's len (a fold op ending, see Looper),
    // where nothing is read: a full pool leaving it unzeroed is harmless there.
    void zero(BlockPool& p, uint32_t from, uint32_t to) {
        lo_ = kInv;
        from += org_; to += org_;
        while (from < to) {
            const uint32_t n = std::min(to - from, kB - from % kB);
            int32_t& b = tab_[from / kB];
            if (b >= 0 && from % kB == 0 && (n == kB || from + n == cap_)) { p.free(b); b = -1; }
            else if (b >= 0) if (float* s = rawAt(p, from)) std::fill(s, s + n, 0.0f);
            from += n;
        }
    }

    // Index from to the buffer's end (the raw margins included) reads 0, every whole block back to the pool.
    void zeroFrom(BlockPool& p, uint32_t from) { if (from + org_ < cap_) zero(p, from, cap_ - org_); }

    // Both walk the table only up to the high-water mark: a snapshot clears and shares every track in one audio block.
    void clear(BlockPool& p) {
        lo_ = kInv;
        for (uint32_t k = 0; k < hi_; ++k) if (tab_[k] >= 0) { p.free(tab_[k]); tab_[k] = -1; }
        hi_ = 0;
        org_ = 0;                                       // an empty buffer has no origin (a re-recording starts at raw 0)
    }

    // This buffer becomes a copy of src (same cap, same origin) by reference: no allocation.
    void shareFrom(BlockPool& p, const TrackBuf& src) {
        if (&src == this) return;
        clear(p);
        setOrigin(src.org_);
        for (uint32_t k = 0; k < src.hi_; ++k) if ((tab_[k] = src.tab_[k]) >= 0) p.addRef(tab_[k]);
        hi_ = src.hi_;
    }

private:
    // kInv: no block kept (i - kInv >= kB for every index below 2^31; buffers are far smaller).
    static constexpr uint32_t kB = BlockPool::kBlock, kInv = 0x80000000u;
    [[gnu::noinline]] void seek(const BlockPool& p, uint32_t k) const {   // raw block k
        static const float zeros[kB] = {};
        lo_ = k * kB - org_;
        rp_ = tab_[k] < 0 ? zeros : p.data(tab_[k]);
    }
    [[gnu::noinline]] float* take(BlockPool& p, uint32_t i, bool soft) {   // rawAt()'s block: none yet, or shared
        int32_t& b = tab_[i / kB];
        const int32_t c = soft ? p.allocSoft() : p.alloc(BlockPool::Kind::Audio);
        if (c < 0) return nullptr;
        if (b >= 0) { std::memcpy(p.data(c), p.data(b), kB * sizeof(float)); p.free(b); }
        b = c;
        lo_ = kInv;
        hi_ = std::max(hi_, i / kB + 1);
        return p.data(b) + i % kB;
    }
    int32_t* tab_ = nullptr;                    // block per kB samples, -1 = none (reads 0)
    uint32_t n_ = 0, cap_ = 0;
    uint32_t hi_ = 0;                           // no block at or past it (take() raises it; zero() leaves it high)
    uint32_t org_ = 0;                          // raw position of index 0
    mutable uint32_t lo_ = kInv;                // the index get()'s kept block starts at (kInv: none)
    mutable const float* rp_ = nullptr;         // its audio (zeros for no block)
};

} // namespace ouro
