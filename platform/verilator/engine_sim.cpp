// engine_sim -- the Strachey engine RTL under Verilator, driven by libstracheydev.
//
// The platform layer for simulation: a Transport that drives the engine's host bus directly
// (no UART), so a run costs only the engine's own cycles. The same Device loader places the
// same .sti image as it would on a board.
//
//   engine_sim x.sti [--ticks N] [--lanes N] [--seed N] [--mhz F]
//
// Prints the checksum line in the format of `strachey run`, plus cycles and, at --mhz, the
// projected ticks per second on hardware.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "Vstrachey_engine.h"
#ifdef ENGINE_PROBE   // the RTL build (a netlist has no internal names)
#include "Vstrachey_engine___024root.h"
#endif
#include "strachey/device.hpp"
#include "strachey/image.hpp"
#include "verilated.h"

using namespace strachey;

namespace {

class Bus : public Transport {
public:
    explicit Bus(Vstrachey_engine* top) : top_(top) {
        top_->host_we = 0;
        top_->rst = 1;
        for (int i = 0; i < 8; ++i) tick();
        top_->rst = 0;
        tick();
    }
    void write(u32 addr, u64 data) override {
        top_->host_addr = addr;
        top_->host_wdata = data;
        top_->host_we = 1;
        tick();
        top_->host_we = 0;
        tick();
    }
    u64 read(u32 addr) override {
        top_->host_addr = addr;
        tick(); tick(); tick();
        return top_->host_rdata;
    }
    void idle() override { for (int i = 0; i < 256; ++i) tick(); }
    std::string name() const override { return "verilator"; }
    u64 cycles() const { return cycles_; }
    bool profile_ = false;
    u64 by_es_[32] = {}, by_cs_[16] = {};

private:
    void tick() {
        top_->clk = 0; top_->eval();
        top_->clk = 1; top_->eval();
        ++cycles_;
#ifdef ENGINE_PROBE
        if (profile_) {   // cycles by controller state, and by core 0's state
            ++by_es_[top_->rootp->strachey_engine__DOT__es & 31];
            ++by_cs_[top_->rootp->strachey_engine__DOT__core__BRA__0__KET____DOT__u__DOT__cs & 15];
        }
#endif
    }
    Vstrachey_engine* top_;
    u64 cycles_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "usage: engine_sim x.sti [--ticks N] [--lanes N] [--seed N] [--mhz F] [--placement] [--pieces K]\n");
        return 2;
    }
    RunOptions o;
    double mhz = 100.0;
    bool show_placement = false;
    unsigned pieces = 1;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto num = [&]() { return std::stoull(argv[++i]); };
        if (a == "--ticks" && i + 1 < argc) o.ticks = num();
        else if (a == "--lanes" && i + 1 < argc) o.lanes = num();
        else if (a == "--seed" && i + 1 < argc) o.seed = num();
        else if (a == "--mhz" && i + 1 < argc) mhz = std::stod(argv[++i]);
        else if (a == "--placement") show_placement = true;
        else if (a == "--pieces" && i + 1 < argc) pieces = static_cast<unsigned>(num());
        else if (a[0] == '+') continue;   // verilator plusargs
        else { std::fprintf(stderr, "engine_sim: unknown option %s\n", a.c_str()); return 2; }
    }
    try {
        std::string path = argv[1];
        Image im = path.size() > 3 && path.substr(path.size() - 3) == ".sg" ? compile(sg::read_file(path))
                                                                            : decode(read_file(path));
        auto top = std::make_unique<Vstrachey_engine>();
        Bus bus(top.get());
        Device dev(bus);
        dev.load(im, pieces);
        if (show_placement) std::printf("%s", dev.placement().c_str());
        bus.profile_ = std::getenv("STRACHEY_PROFILE") != nullptr;
        DeviceRun r = dev.run(o);
        if (bus.profile_) {   // names as in strachey_engine.v and strachey_core.v
            static const char* es[32] = {};
            es[0] = "IDLE"; es[1] = "INIT"; es[3] = "LANE"; es[4] = "LANEW"; es[6] = "SYNC"; es[7] = "STIM4";
            es[8] = "GO"; es[9] = "RUN"; es[12] = "OUT"; es[13] = "OUT1"; es[15] = "COPY";
            es[16] = "NEXT"; es[17] = "FAIL"; es[19] = "FREC"; es[20] = "FSCAN"; es[22] = "DRAIN"; es[23] = "FWAIT";
            static const char* cs[16] = {"IDLE", "NJ0", "NJ1", "NJ", "J0", "J1", "J2", "J3", "J4", "ARG", "EV", "ROOT", "FIN"};
            const double t = double(o.ticks * o.lanes);
            std::printf("profile, cycles a tick: controller");
            for (int k = 0; k < 32; ++k)
                if (bus.by_es_[k]) std::printf(" %s %.1f", es[k] ? es[k] : "?", bus.by_es_[k] / t);
            std::printf("\nprofile, cycles a tick: core 0");
            for (int k = 0; k < 16; ++k)
                if (bus.by_cs_[k]) std::printf(" %s %.1f", cs[k] ? cs[k] : "?", bus.by_cs_[k] / t);
            std::printf("\n");
        }
        if (r.failed) {
            std::printf("FAILED at tick %llu lane %llu: %s\n", (unsigned long long)r.fail_tick,
                        (unsigned long long)r.fail_lane, r.failure.c_str());
            return 1;
        }
        const double tps = r.cycles ? (double)(o.ticks * o.lanes) * mhz * 1e6 / (double)r.cycles : 0;
        std::printf("checksum %016llx  ticks=%llu lanes=%llu seed=%llu  cores=%llu  reductions=%llu  "
                    "cycles=%llu (%.1f/reduction)  %.0f ticks/s at %.0f MHz\n",
                    (unsigned long long)r.checksum, (unsigned long long)o.ticks, (unsigned long long)o.lanes,
                    (unsigned long long)o.seed, (unsigned long long)dev.info().ncores,
                    (unsigned long long)r.reductions, (unsigned long long)r.cycles,
                    r.reductions ? (double)r.cycles / (double)r.reductions : 0.0, tps, mhz);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_sim: %s\n", e.what());
        return 1;
    }
    return 0;
}
