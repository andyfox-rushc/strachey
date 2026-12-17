// strachey_fpga -- host driver for the Strachey overlay, running against the
// Verilator model of the RTL.
//
// Everything this program does to the overlay goes through the 64-bit
// register bus (host_we / host_addr / host_wdata / host_rdata), exactly as a
// driver on a board would through an AXI4-Lite or PCIe BAR bridge: load the
// image (instruction memories, register-file constants, I/O tables), then for
// each lane reset the register state, start N ticks, poll for completion and
// read back the checksum, trace and performance counters.
//
// usage: strachey_fpga image.sgo [--ticks N] [--lanes L] [--seed S] [--trace K] [--fmhz F]
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "Vstrachey_overlay.h"
#include "verilated.h"

struct Ins { uint64_t f[15]; };
struct InEnt { uint64_t k, pe, addr; int64_t lo; uint64_t span; };
struct OutEnt { uint64_t k, pe, addr, flag; std::string name; };
struct Image {
    int npe = 0, width = 0, aw = 0, iw = 0;
    long ticklen = 0;
    std::vector<std::vector<Ins>> progs;
    std::vector<std::array<int64_t, 3>> preload, reginit;
    std::vector<InEnt> ins;
    std::vector<OutEnt> outs;
    std::map<int, std::string> fails;
};

static void die(const char *m, const char *a = "") {
    fprintf(stderr, "strachey_fpga: %s%s\n", m, a);
    exit(2);
}

static Image load_image(const char *path) {
    std::ifstream f(path);
    if (!f) die("cannot open ", path);
    Image im;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream s(line);
        std::string k;
        if (!(s >> k)) continue;
        if (k == "strachey-overlay" || k == "stat") continue;
        if (k == "config") s >> im.npe >> im.width >> im.aw >> im.iw;
        else if (k == "ticklen") s >> im.ticklen;
        else if (k == "fail") { int i; std::string n; s >> i >> n; im.fails[i] = n; }
        else if (k == "in") { InEnt e; s >> e.k >> e.pe >> e.addr >> e.lo >> e.span; im.ins.push_back(e); }
        else if (k == "out") { OutEnt e; s >> e.k >> e.pe >> e.addr >> e.flag >> e.name; im.outs.push_back(e); }
        else if (k == "rf" || k == "reg") {
            std::array<int64_t, 3> r; s >> r[0] >> r[1] >> r[2];
            (k == "rf" ? im.preload : im.reginit).push_back(r);
        } else if (k == "pe") im.progs.emplace_back();
        else if (k == "i") {
            Ins in; long long v;
            for (int j = 0; j < 15; j++) { s >> v; in.f[j] = (uint64_t)v; }
            im.progs.back().push_back(in);
        } else die("bad image line: ", line.c_str());
    }
    return im;
}

static uint64_t sm64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    uint64_t z = x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

// ------------------------------------------------------------- bus access
static Vstrachey_overlay *top;
static uint64_t cycles;
static void step_clock() {
    top->clk = 0; top->eval();
    top->clk = 1; top->eval();
    cycles++;
}
static void wr(uint32_t a, uint64_t d) {
    top->host_we = 1; top->host_addr = a; top->host_wdata = d;
    step_clock();
    top->host_we = 0;
}
static uint64_t rd(uint32_t a) {      // 2-cycle read latency
    top->host_addr = a;
    step_clock();
    step_clock();
    return top->host_rdata;
}
enum { CTRL = 0, STATUS = 1, NTICKS = 2, SEED = 3, TICK = 4, CSUM = 5, FAIL_INFO = 6,
       FAIL_TICK = 7, NIN = 8, NOUT = 9, TRACE_N = 10, CYC_COMPUTE = 11, CYC_TOTAL = 12,
       CYC_MAXTICK = 13, CONFIG = 14 };
static uint32_t A(int region, int pe, int low) { return ((uint32_t)region << 22) | ((uint32_t)pe << 16) | (uint32_t)low; }
static uint32_t A_in(int e, int f) { return A(1, 0, (e << 3) | f); }
static uint32_t A_out(int e, int f) { return A(2, 0, (e << 3) | f); }
static uint32_t A_rf(int pe, int s) { return A(4, pe, s); }
static uint32_t A_im(int pe, int i, int part) { return A(5, pe, (i << 2) | part); }

static void setbits(uint64_t *w, int pos, int width, uint64_t v) {
    for (int b = 0; b < width; b++)
        if ((v >> b) & 1) w[(pos + b) / 64] |= 1ULL << ((pos + b) % 64);
}

int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);
    const char *path = nullptr;
    long ticks = 1000, lanes = 1, trace = 0;
    uint64_t seed = 1;
    double fmhz = 250.0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { if (i + 1 >= argc) die("missing value for ", a.c_str()); return argv[++i]; };
        if (a == "--ticks") ticks = atol(next());
        else if (a == "--lanes") lanes = atol(next());
        else if (a == "--seed") seed = strtoull(next(), 0, 10);
        else if (a == "--trace") trace = atol(next());
        else if (a == "--fmhz") fmhz = atof(next());
        else if (a[0] == '+') ;   // verilator args
        else if (a[0] == '-') die("unknown option ", a.c_str());
        else path = argv[i];
    }
    if (!path) die("usage: strachey_fpga image.sgo [--ticks N] [--lanes L] [--seed S] [--trace K] [--fmhz F]");
    Image im = load_image(path);

    top = new Vstrachey_overlay;
    top->rst = 1;
    for (int i = 0; i < 4; i++) step_clock();
    top->rst = 0;
    step_clock();

    // check the image fits this overlay build
    uint64_t cfg = rd(CONFIG);
    int hw_npe = (cfg >> 32) & 0xffff, hw_w = (cfg >> 16) & 0xffff, hw_aw = (cfg >> 8) & 0xff, hw_iw = cfg & 0xff;
    size_t maxprog = 0;
    for (auto &p : im.progs) maxprog = std::max(maxprog, p.size());
    if (im.npe > hw_npe || im.width != hw_w || im.aw != hw_aw || maxprog > (1UL << hw_iw)) {
        fprintf(stderr, "strachey_fpga: image needs npe=%d W=%d AW=%d IW=%d; overlay has npe=%d W=%d AW=%d IW=%d\n",
                im.npe, im.width, im.aw, im.iw, hw_npe, hw_w, hw_aw, hw_iw);
        return 2;
    }
    const int P_DST = 6, P_A = 7 + im.aw, P_B = 8 + 2 * im.aw, P_C = 9 + 3 * im.aw,
              P_AUX = 10 + 4 * im.aw, P_IMM = 26 + 4 * im.aw, P_REN = P_IMM + im.width;

    // ---- load: instruction memories (unused PEs get a lone END)
    uint64_t t0 = cycles;
    for (int p = 0; p < hw_npe; p++) {
        std::vector<Ins> prog;
        if (p < (int)im.progs.size()) prog = im.progs[p];
        else { Ins e{}; e.f[0] = 1; prog.push_back(e); }
        if ((long)prog.size() > (1L << hw_iw)) die("program too long for IMEM");
        for (size_t i = 0; i < prog.size(); i++) {
            uint64_t w[3] = {0, 0, 0};
            const uint64_t *f = prog[i].f;
            setbits(w, 0, 6, f[0]);
            setbits(w, P_DST, im.aw, f[1]); setbits(w, P_DST + im.aw, 1, f[2]);
            setbits(w, P_A, im.aw, f[3]);   setbits(w, P_A + im.aw, 1, f[4]);
            setbits(w, P_B, im.aw, f[5]);   setbits(w, P_B + im.aw, 1, f[6]);
            setbits(w, P_C, im.aw, f[7]);   setbits(w, P_C + im.aw, 1, f[8]);
            setbits(w, P_AUX, 16, f[9]);    setbits(w, P_IMM, im.width, f[10]);
            setbits(w, P_REN, 1, f[11]);    setbits(w, P_REN + 1, 1, f[12]);
            setbits(w, P_REN + 2, 8, f[13]); setbits(w, P_REN + 10, im.aw, f[14]);
            for (int part = 0; part < 3; part++) wr(A_im(p, (int)i, part), w[part]);
        }
    }
    for (auto &r : im.preload) wr(A_rf((int)r[0], (int)r[1]), (uint64_t)r[2]);
    for (size_t e = 0; e < im.ins.size(); e++) {
        const InEnt &x = im.ins[e];
        wr(A_in(e, 0), x.pe); wr(A_in(e, 1), x.addr); wr(A_in(e, 2), (uint64_t)x.lo);
        wr(A_in(e, 3), x.span); wr(A_in(e, 5), (x.span & (x.span - 1)) == 0);
    }
    for (size_t e = 0; e < im.outs.size(); e++) {
        const OutEnt &x = im.outs[e];
        wr(A_out(e, 0), x.pe); wr(A_out(e, 1), x.addr); wr(A_out(e, 2), x.flag);
    }
    wr(NIN, im.ins.size()); wr(NOUT, im.outs.size());
    wr(SEED, seed); wr(NTICKS, ticks);
    uint64_t load_cycles = cycles - t0;

    // ---- run each lane
    std::vector<int64_t> tracebuf;
    uint64_t run_cycles = 0;
    wr(CTRL, 4);   // clear checksum and counters
    for (long lane = 0; lane < lanes; lane++) {
        for (auto &r : im.reginit) {
            wr(A_rf((int)r[0], (int)r[1]), (uint64_t)r[2]);
            wr(A_rf((int)r[0], (int)(r[1] ^ 1)), 0);
        }
        for (size_t e = 0; e < im.ins.size(); e++)
            wr(A_in(e, 4), sm64(im.ins[e].k ^ sm64((uint64_t)lane)));
        for (size_t e = 0; e < im.outs.size(); e++)
            wr(A_out(e, 3), sm64(im.outs[e].k ^ sm64((uint64_t)lane ^ 0x5157)));
        wr(TRACE_N, lane == 0 ? trace : 0);
        wr(CTRL, 2);   // reset tick, parity and failure state
        uint64_t r0 = cycles;
        wr(CTRL, 1);   // start
        while (rd(STATUS) & 1) step_clock();
        run_cycles += cycles - r0;
        uint64_t st = rd(STATUS);
        if (st & 8) {
            uint64_t fi = rd(FAIL_INFO);
            int id = fi & 0xffff, pe = (fi >> 16) & 0xffff;
            std::string name = im.fails.count(id) ? im.fails[id] : "?";
            printf("FAIL: %s failed at tick %llu, lane %ld (PE %d)\n", name.c_str(),
                   (unsigned long long)rd(FAIL_TICK), lane, pe);
            return 1;
        }
        if (lane == 0)
            for (long t = 0; t < trace && t < ticks; t++)
                for (size_t k = 0; k < im.outs.size(); k++)
                    tracebuf.push_back((int64_t)rd(A(3, 0, (int)(t * im.outs.size() + k))));
    }
    for (long t = 0; t < trace && t < ticks; t++) {
        printf("t=%-5ld", t);
        for (size_t k = 0; k < im.outs.size(); k++)
            printf(" %s=%lld", im.outs[k].name.c_str(), (long long)tracebuf[t * im.outs.size() + k]);
        printf("\n");
    }
    uint64_t csum = rd(CSUM), cc = rd(CYC_COMPUTE), ct = rd(CYC_TOTAL), cm = rd(CYC_MAXTICK);
    double n = (double)ticks * lanes;
    printf("checksum %016llx  ticks=%ld lanes=%ld seed=%llu  [fpga overlay, %d PEs]\n",
           (unsigned long long)csum, ticks, lanes, (unsigned long long)seed, hw_npe);
    printf("load %llu bus cycles | per tick: compute %.1f (max %llu, compiler %ld), "
           "with I/O %.1f cycles\n",
           (unsigned long long)load_cycles, cc / n, (unsigned long long)cm, im.ticklen, ct / n);
    printf("at %.0f MHz: %.3g design-cycles/s compute-bound, %.3g with on-chip stimulus/checksum\n",
           fmhz, fmhz * 1e6 / (cc / n), fmhz * 1e6 / (ct / n));
    (void)run_cycles;
    delete top;
    return 0;
}
