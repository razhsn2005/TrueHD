#include "residual.hpp"

#include "bits.hpp"
#include "mlp.hpp"

#include <algorithm>
#include <bit>
#include <vector>

namespace thd::enc {
namespace {
constexpr unsigned symbols[] = {1, 18, 16, 15};

int bias(Coding code, unsigned q) {
    mlp::ChannelParams p;
    p.huff_offset = code.offset;
    p.huff_lsbs = code.lsbs;
    p.codebook = code.book;
    return mlp::compute_sign_huff_offset(p, q);
}

struct Transition {
    int h, delta;
};
} // namespace

unsigned trailing_zeroes(std::span<const int32_t> samples) {
    uint32_t used = 0;
    for (auto x : samples)
        used |= static_cast<uint32_t>(x);
    return std::min(15, std::countr_zero(used));
}

unsigned channel_bits(Coding old, Coding code, unsigned fir_bits) {
    if (code == old && !fir_bits)
        return 0;
    // FIR/IIR/offset flags, book and L, optional filter and signed offset.
    return 10 + fir_bits + (old.offset != code.offset ? 15 : 0);
}

ResidualChoice choose_residual(std::span<const int32_t> residual, unsigned q, Coding old, unsigned fir_bits) {
    ResidualChoice best;
    if (residual.empty() || q > 15 || residual.size() > 160)
        return best;
    if (q && trailing_zeroes(residual) < q)
        return best;
    const auto [low, high] = std::minmax_element(residual.begin(), residual.end());
    const int64_t minimum = *low >> q, maximum = *high >> q;
    const unsigned n = residual.size();
    unsigned best_cost = UINT32_MAX;
    std::vector<Transition> events;
    for (unsigned j = 0; j <= 3; ++j) {
        const unsigned shortest = j ? 4 - j : 0;
        for (unsigned b = 0; b <= 24 - q; ++b) {
            if (n * (b + shortest) > best_cost)
                break;
            const int64_t step = int64_t{1} << b;
            if (maximum - minimum >= symbols[j] * step)
                continue;
            const int64_t a = bias({j, b + q, 0}, q);
            const int64_t lo = std::max<int64_t>(-16384, maximum - a - symbols[j] * step + 1);
            const int64_t hi = std::min<int64_t>(16383, minimum - a);
            if (lo > hi)
                continue;
            auto consider = [&](int h, unsigned bits) {
                Coding code{j, b + q, h};
                const unsigned cost = bits + channel_bits(old, code, fir_bits);
                const unsigned changes = (code != old) + (code.offset != old.offset);
                if (cost < best_cost || (cost == best_cost && changes < best.changes)) {
                    best_cost = cost;
                    best = {code, bits, changes};
                }
            };
            // Within a constant-length run, only the old offset can save header bits.
            auto run = [&](int first, int last, int bits) {
                if (old.offset >= first && old.offset <= last)
                    consider(old.offset, bits);
                if (first <= 0 && last >= 0)
                    consider(0, bits);
                consider(first, bits);
                consider(last, bits);
            };
            if (j == 0) {
                run(lo, hi, b * n);
                continue;
            }
            const auto& table = mlp::kHuffmanCodebooks[j - 1];
            int bits = b * n;
            events.clear();
            for (auto v : residual) {
                const int64_t u = (v >> q) - a;
                unsigned sym = (u - lo) >> b;
                bits += table[sym].length;
                // As h rises, a symbol decreases by one at each crossing.
                while (sym && u - sym * step < hi) {
                    const int delta = table[sym - 1].length - table[sym].length;
                    if (delta)
                        events.push_back({static_cast<int>(u - sym * step + 1), delta});
                    --sym;
                }
            }
            std::sort(events.begin(), events.end(), [](auto x, auto y) { return x.h < y.h; });
            int first = lo;
            for (auto event : events) {
                if (event.h > first)
                    run(first, event.h - 1, bits);
                bits += event.delta;
                first = event.h;
            }
            run(first, hi, bits);
        }
    }
    return best;
}

bool put_residual(BitWriter& writer, int32_t value, unsigned q, Coding code) {
    if (q > 15 || code.lsbs < q || code.lsbs > 24 || code.book > 3 ||
        code.offset < -16384 || code.offset > 16383 || (value & ((1 << q) - 1)))
        return false;
    const auto b = code.lsbs - q;
    const int64_t t = int64_t{value >> q} - bias(code, q);
    if (t < 0 || (t >> b) >= symbols[code.book])
        return false;
    if (code.book) {
        const auto vlc = mlp::kHuffmanCodebooks[code.book - 1][t >> b];
        writer.put(vlc.length, vlc.code);
    }
    writer.put(b, static_cast<uint32_t>(t) & ((1u << b) - 1));
    return !writer.error();
}
} // namespace thd::enc
