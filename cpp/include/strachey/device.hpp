// libstracheydev: run a portable image on a Strachey engine (an FPGA, or the RTL in simulation).
//
// The engine is a word-addressed bus (rtl/engine/engine_map.md). The Device loader is where
// load-time adaptation happens (spec §6.4): it reads the engine's core count and memory sizes,
// places instances on cores, and translates the image into the engine's tables. The image
// itself is never changed, so one .sti runs on any engine. An image that does not fit is
// refused with a message, never truncated.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "strachey/image.hpp"
#include "strachey/reduce.hpp"

namespace strachey {

// How the host reaches the engine's bus. Writes may be buffered until flush() or a read.
class Transport {
public:
    virtual ~Transport() = default;
    virtual void write(u32 addr, u64 data) = 0;
    virtual u64 read(u32 addr) = 0;
    virtual void flush() {}
    virtual void idle() {}            // called while polling a running engine
    virtual std::string name() const = 0;
};

// A serial line: the board's USB-UART (e.g. /dev/ttyUSB0) or the simulator's pseudo-terminal.
// Protocol 0.2 (rtl/link/strachey_uart_bridge.v), DLE = 0x10: DLE 'W' a[4] d[8];
// DLE 'R' a[4] -> d[8]; DLE 'P' -> 'p'. Bytes outside frames belong to the prompt's console.
std::unique_ptr<Transport> open_serial(const std::string& path, unsigned baud = 115200);

struct EngineInfo {
    u64 magic = 0, ncores = 0;
    unsigned code_bits = 0, root_bits = 0, type_bits = 0, job_bits = 0, state_bits = 0, out_bits = 0,
             heap_bits = 0, arg_bits = 0, io_bits = 0;
};

struct DeviceRun : RunResult {
    u64 cycles = 0;     // engine clock cycles for the run
};

class Device {
public:
    explicit Device(Transport& t);
    const EngineInfo& info() const { return info_; }
    // Throws Error if the image does not fit. A process too large for one template (locals or
    // arguments) is split into pieces that fit (split.hpp); pieces > 1 asks for at least that
    // many pieces of a large process, so that it uses several cores.
    void load(const Image& im, unsigned pieces = 1);
    DeviceRun run(const RunOptions& opt);   // opt.threads is ignored: the engine has its cores
    // Interactive access (M8), after load: the state index of instance `inst`'s register or
    // memory `name` (its first word), or -1; a word of the state vector (region 10; a memory
    // word comes from its owner core); a system output of the last tick run (region 11).
    // run_more continues from the current state for `ticks` more ticks (CTRL continue).
    i64 state_index(const std::string& inst, const std::string& name) const;
    u64 peek(u64 index);
    void poke(u64 index, u64 value);
    u64 output(u32 k);
    DeviceRun run_more(u64 ticks);
    const Image& image() const { return *im_; }
    std::string placement() const { return placement_; }
    std::string split_report() const { return split_report_; }   // "" unless the loader split a process

private:
    Transport& t_;
    EngineInfo info_;
    const Image* im_ = nullptr;
    Image split_;   // the image loaded, when the loader split a process
    u64 nstate_ = 0;
    std::vector<u64> sbase_, mbase_;
    std::string placement_, split_report_;
};

}  // namespace strachey
