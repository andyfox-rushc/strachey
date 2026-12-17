// div_test -- strachey_div against 128-bit integer arithmetic, on random and edge-case operands.
//
//   div_test [--count N] [--seed S]
//
// Prints "divider: N divisions agree" or the first disagreements, and the mean cycles per
// division. Exit status 1 on any disagreement.
#include "Vstrachey_div.h"
#include "verilated.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

using u64 = std::uint64_t;
using u128 = unsigned __int128;

static u64 sm(u64& s) {   // splitmix64
    u64 z = (s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    u64 count = 200000, seed = 1;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--count" && i + 1 < argc) count = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
    }
    Vstrachey_div m;
    auto tick = [&] { m.clk = 0; m.eval(); m.clk = 1; m.eval(); };
    m.rst = 1; m.start = 0; tick(); tick(); m.rst = 0; tick();
    u64 s = seed, bad = 0, cycles = 0;
    for (u64 t = 0; t < count; ++t) {
        // operand sizes from 0 to 128 / 64 bits, so short and long divisions both occur
        int nb = static_cast<int>(sm(s) % 129), db = 1 + static_cast<int>(sm(s) % 64);
        u128 n = (u128(sm(s)) << 64) | sm(s);
        n = nb == 0 ? 0 : nb == 128 ? n : n & ((u128(1) << nb) - 1);
        u64 d = sm(s);
        d = db == 64 ? d : d & ((u64(1) << db) - 1);
        if (d == 0) d = 1;
        switch (t % 7) {   // edge cases
            case 0: d = 1; break;
            case 1: n = u128(d) * (sm(s) % 1000) + (d - 1); break;        // remainder d-1
            case 2: n = u128(d) * u128(sm(s)); break;                     // remainder 0
            case 3: d = ~u64(0) - (sm(s) & 7); break;                      // divisor near 2^64
            default: break;
        }
        for (int w = 0; w < 4; ++w) m.n[w] = static_cast<std::uint32_t>(n >> (32 * w));
        m.d = d;
        m.start = 1; tick(); m.start = 0;
        u64 c = 1;
        while (!m.done) { tick(); ++c; if (c > 1000) break; }
        cycles += c;
        u128 q = 0;
        for (int w = 3; w >= 0; --w) q = (q << 32) | m.q[w];
        const u64 r = m.r;
        if (q != n / d || r != static_cast<u64>(n % d)) {
            if (++bad <= 5)
                std::printf("DIFF n=%016llx%016llx d=%016llx: q=%016llx%016llx r=%016llx\n",
                            (unsigned long long)(n >> 64), (unsigned long long)n, (unsigned long long)d,
                            (unsigned long long)(q >> 64), (unsigned long long)q, (unsigned long long)r);
        }
        tick();
    }
    std::printf("divider: %llu divisions %s (mean %.1f cycles)\n", (unsigned long long)count,
                bad ? "DISAGREE" : "agree", double(cycles) / double(count));
    return bad ? 1 : 0;
}
