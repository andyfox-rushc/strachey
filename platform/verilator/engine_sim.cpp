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
#include <cstring>
#include <memory>
#include <string>

#include "Vstrachey_engine.h"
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

private:
    void tick() {
        top_->clk = 0; top_->eval();
        top_->clk = 1; top_->eval();
        ++cycles_;
    }
    Vstrachey_engine* top_;
    u64 cycles_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "usage: engine_sim x.sti [--ticks N] [--lanes N] [--seed N] [--mhz F] [--placement]\n");
        return 2;
    }
    RunOptions o;
    double mhz = 100.0;
    bool show_placement = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto num = [&]() { return std::stoull(argv[++i]); };
        if (a == "--ticks" && i + 1 < argc) o.ticks = num();
        else if (a == "--lanes" && i + 1 < argc) o.lanes = num();
        else if (a == "--seed" && i + 1 < argc) o.seed = num();
        else if (a == "--mhz" && i + 1 < argc) mhz = std::stod(argv[++i]);
        else if (a == "--placement") show_placement = true;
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
        dev.load(im);
        if (show_placement) std::printf("%s", dev.placement().c_str());
        DeviceRun r = dev.run(o);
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
