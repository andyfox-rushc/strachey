#include "strachey/device.hpp"
#include "strachey/split.hpp"

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>

namespace strachey {

// ------------------------------------------------------------------ register map

namespace reg {
constexpr u32 region(u32 r) { return r << 22; }
constexpr u32 kMagic = 0, kNcores = 1, kWidths = 2, kWidths2 = 3;
constexpr u32 kTicks = 8, kLanes = 9, kSeed = 10, kNstate = 11, kNin = 12, kNout = 13, kNmem = 14;
constexpr u32 kTick = 25, kState = 10u << 22, kOutv = 11u << 22;
constexpr u32 kCtrl = 16, kStatus = 17, kChecksum = 18, kFailTick = 19, kFailLane = 20, kFailInfo = 21,
              kFailValue = 22, kCycles = 23, kReductions = 24;
constexpr u32 kCode = region(1), kRoot = region(2), kTdesc = region(3), kType = region(4), kJob = region(5),
              kInit = region(6), kOwn = region(7), kOutt = region(8), kInput = region(9);
constexpr u64 kMagicValue = 0x5354524500000003ull;   // "STRE", engine interface 0.3
}  // namespace reg

// ------------------------------------------------------------------ serial transport

namespace {

class Serial : public Transport {
    static constexpr u8 kDle = 0x10;   // frames the host link's commands; other bytes are console
public:
    Serial(const std::string& path, unsigned baud) : path_(path) {
        fd_ = ::open(path.c_str(), O_RDWR | O_NOCTTY);
        if (fd_ < 0) throw Error("cannot open " + path + ": " + std::strerror(errno));
        termios tio{};
        if (tcgetattr(fd_, &tio) == 0) {
            cfmakeraw(&tio);
            speed_t sp = baud == 921600 ? B921600 : baud == 460800 ? B460800 : baud == 230400 ? B230400 : B115200;
            cfsetispeed(&tio, sp);
            cfsetospeed(&tio, sp);
            tio.c_cflag |= CLOCAL | CREAD;
            tio.c_cc[VMIN] = 0;
            tio.c_cc[VTIME] = 0;
            tcsetattr(fd_, TCSANOW, &tio);
        }
        sync();
    }
    ~Serial() override { if (fd_ >= 0) ::close(fd_); }

    void write(u32 addr, u64 data) override {
        buf_.push_back(kDle);
        buf_.push_back('W');
        put(addr, 4);
        put(data, 8);
        if (buf_.size() > 4096) flush();
    }
    u64 read(u32 addr) override {
        buf_.push_back(kDle);
        buf_.push_back('R');
        put(addr, 4);
        flush();
        u8 b[8];
        try {
            recv(b, 8, timeout_ms_);
        } catch (const Error& e) {
            std::ostringstream m;
            m << e.what() << " reading engine word 0x" << std::hex << addr;
            throw Error(m.str());
        }
        u64 v = 0;
        for (int i = 7; i >= 0; --i) v = (v << 8) | b[i];
        return v;
    }
    void flush() override {
        std::size_t off = 0;
        while (off < buf_.size()) {
            ssize_t n = ::write(fd_, buf_.data() + off, buf_.size() - off);
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) { std::this_thread::sleep_for(std::chrono::microseconds(100)); continue; }
                throw Error(path_ + ": write failed: " + std::strerror(errno));
            }
            off += static_cast<std::size_t>(n);
        }
        buf_.clear();
    }
    void idle() override { std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    std::string name() const override { return "serial " + path_; }

private:
    void put(u64 v, int n) { for (int i = 0; i < n; ++i) buf_.push_back(static_cast<u8>(v >> (8 * i))); }
    void recv(u8* b, std::size_t n, int timeout_ms) {
        std::size_t got = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (got < n) {
            pollfd p{fd_, POLLIN, 0};
            int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            deadline - std::chrono::steady_clock::now()).count());
            if (left <= 0 || ::poll(&p, 1, left) <= 0) throw Error(path_ + ": no reply from the engine (timeout)");
            ssize_t k = ::read(fd_, b + got, n - got);
            if (k > 0) got += static_cast<std::size_t>(k);
        }
    }
    // A few pings, then drain (console output from the prompt, stale replies), then a ping that
    // must be answered and a read of the engine's magic word, which proves the byte stream is
    // aligned: a slow device (a simulation) can still be sending replies to the first pings.
    // If it is not, drain longer and try again.
    void sync() {
        u8 junk[256];
        for (int i = 0; i < 4; ++i) { buf_.push_back(kDle); buf_.push_back('P'); }
        flush();
        for (int attempt = 0; attempt < 5; ++attempt) {
            const int quiet = 20 << (2 * attempt);   // 20 ms .. 5 s
            std::this_thread::sleep_for(std::chrono::milliseconds(quiet));
            pollfd p{fd_, POLLIN, 0};
            while (::poll(&p, 1, quiet) > 0 && ::read(fd_, junk, sizeof junk) > 0) {}
            buf_.push_back(kDle);
            buf_.push_back('P');
            flush();
            u8 c = 0;
            recv(&c, 1, timeout_ms_);
            if (c != 'p') continue;
            buf_.push_back(kDle);
            buf_.push_back('R');
            put(reg::kMagic, 4);
            flush();
            u8 b[8];
            recv(b, 8, timeout_ms_);
            u64 v = 0;
            for (int i = 7; i >= 0; --i) v = (v << 8) | b[i];
            if (v == reg::kMagicValue) return;
        }
        throw Error(path_ + ": cannot synchronise with the engine (unexpected replies to ping)");
    }

    std::string path_;
    int fd_ = -1;
    std::vector<u8> buf_;
    // a reply waits behind every byte sent before it; a simulated board is much slower than a
    // real one, so its tests raise this (STRACHEY_TIMEOUT_MS)
    int timeout_ms_ = [] {
        const char* e = std::getenv("STRACHEY_TIMEOUT_MS");
        return e ? std::max(100, std::atoi(e)) : 5000;
    }();
};

}  // namespace

std::unique_ptr<Transport> open_serial(const std::string& path, unsigned baud) {
    return std::make_unique<Serial>(path, baud);
}

// ------------------------------------------------------------------ device

Device::Device(Transport& t) : t_(t) {
    info_.magic = t_.read(reg::kMagic);
    if (info_.magic != reg::kMagicValue) {
        std::ostringstream m;
        m << t_.name() << ": not a Strachey engine (magic " << std::hex << info_.magic << ")";
        throw Error(m.str());
    }
    info_.ncores = t_.read(reg::kNcores);
    u64 w = t_.read(reg::kWidths), w2 = t_.read(reg::kWidths2);
    info_.type_bits = w & 0xff; info_.job_bits = (w >> 8) & 0xff; info_.state_bits = (w >> 16) & 0xff;
    info_.out_bits = (w >> 24) & 0xff; info_.heap_bits = (w >> 32) & 0xff; info_.arg_bits = (w >> 40) & 0xff;
    info_.io_bits = (w >> 48) & 0xff;
    info_.code_bits = w2 & 0xff; info_.root_bits = (w2 >> 8) & 0xff;
}

void Device::load(const Image& im0, unsigned pieces) {
    verify(im0);
    const EngineInfo& E = info_;
    // load-time adaptation: a process larger than a template may be is split (split.hpp)
    std::string split_report;
    const Image* imp = &im0;
    {
        SplitOptions so;
        so.max_locals = static_cast<u32>(std::min<u64>(u64(1) << E.heap_bits, 4095));
        so.max_args = static_cast<u32>(u64(1) << E.arg_bits);
        // more pieces duplicate more shared logic: ask for fewer while the code store overflows
        auto code = [](const Image& m) {
            u64 n = 0;
            for (auto& tp : m.templates) n += tp.locals.size();
            return n;
        };
        for (so.pieces = std::max(1u, std::min(pieces, static_cast<unsigned>(E.ncores)));; --so.pieces) {
            if (fits(im0, so) && so.pieces == 1) break;
            SplitResult r = split(im0, so);
            if (so.pieces > 1 && code(r.image) > (u64(1) << E.code_bits)) continue;
            if (r.changed) {
                split_ = std::move(r.image);
                imp = &split_;
                split_report = r.report;
            }
            break;
        }
    }
    const Image& im = *imp;
    auto fits = [&](u64 n, unsigned bits, const std::string& what) {
        if (n > (u64(1) << bits))
            throw Error("image does not fit this engine: " + what + " needs " + std::to_string(n) +
                        ", the engine has " + std::to_string(u64(1) << bits));
    };
    const u32 N = static_cast<u32>(im.insts.size());
    const u32 P = static_cast<u32>(E.ncores);

    // ---- placement: largest templates first, onto the least-loaded core
    std::vector<u32> core_of(N);
    {
        std::vector<u32> order(N);
        for (u32 u = 0; u < N; ++u) order[u] = u;
        auto size = [&](u32 u) { return im.templates[im.procs[im.insts[u].proc].step].locals.size(); };
        std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return size(a) > size(b); });
        std::vector<std::size_t> load(P, 0);
        for (u32 u : order) {
            u32 c = static_cast<u32>(std::min_element(load.begin(), load.end()) - load.begin());
            core_of[u] = c;
            load[c] += size(u);
        }
    }

    // ---- types
    fits(im.types.size(), E.type_bits, "types");
    for (u32 t = 0; t < im.types.size(); ++t) {
        t_.write(reg::kType + 2 * t, static_cast<u64>(im.types[t].lo));
        t_.write(reg::kType + 2 * t + 1, static_cast<u64>(im.types[t].hi));
    }
    // ---- templates: spine nodes into CODE, root tuple into ROOT
    fits(im.templates.size(), E.type_bits, "templates");
    // the table pool (image 0.3) goes into ROOT after every root tuple; a tbl node's offset is
    // relocated to it as the code is written
    u64 tbase = 0;
    for (auto& tp : im.templates) tbase += tp.locals[tp.root].atoms.size() - 1;
    fits(tbase + im.table_words.size(), E.root_bits, "root atoms and table words");
    for (std::size_t k = 0; k < im.table_words.size(); ++k)
        t_.write(reg::kRoot + static_cast<u32>(tbase + k), static_cast<u64>(im.table_words[k]));
    u64 cbase = 0, rbase = 0;
    for (u32 t = 0; t < im.templates.size(); ++t) {
        const Template& tp = im.templates[t];
        const auto& root = tp.locals[tp.root].atoms;
        fits(tp.locals.size(), E.heap_bits, "locals in " + tp.name);
        fits(root.size() - 1, 12, "root tuple of " + tp.name);
        fits(cbase + tp.locals.size(), E.code_bits, "code nodes");
        fits(rbase + root.size() - 1, E.root_bits, "root atoms");
        for (u32 j = 0; j < tp.locals.size(); ++j) {
            // the root tuple goes to ROOT; its code slot gets a zero head, which an in-order
            // core passes over (it is not a PRI node)
            if (j == tp.root) { t_.write(reg::kCode + static_cast<u32>(4 * (cbase + j)), 0); continue; }
            auto a = tp.locals[j].atoms;
            if (atom::tag(a[0]) == Tag::Pri && atom::pri_op(a[0]) == Op::Tbl)
                a[1] = atom::integer(static_cast<i64>(tbase) + atom::int_value(a[1]));
            for (u32 w = 0; w < 4; ++w) t_.write(reg::kCode + static_cast<u32>(4 * (cbase + j) + w), w < a.size() ? a[w] : 0);
        }
        for (std::size_t k = 1; k < root.size(); ++k) t_.write(reg::kRoot + static_cast<u32>(rbase + k - 1), root[k]);
        u64 d = cbase | (u64(tp.locals.size()) << 20) | (rbase << 32) | (u64(root.size() - 1) << 52);
        t_.write(reg::kTdesc + t, d);
        cbase += tp.locals.size();
        rbase += root.size() - 1;
    }
    // ---- state vector: system inputs first, then each instance's registers
    const u64 nin = im.input_names.size();
    fits(nin, E.io_bits, "system inputs");
    fits(im.outputs.size(), E.io_bits, "system outputs");
    std::vector<u64> sbase(N), obase(N);
    u64 s = nin, o = 0;
    for (u32 u = 0; u < N; ++u) {
        const ProcRec& p = im.procs[im.insts[u].proc];
        sbase[u] = s;
        obase[u] = o;
        for (std::size_t r = 0; r < p.init.size(); ++r) {
            t_.write(reg::kInit + static_cast<u32>(s + r), static_cast<u64>(p.init[r]));
            t_.write(reg::kOwn + static_cast<u32>(s + r), core_of[u]);
        }
        s += p.init.size();
        o += p.out_names.size();
    }
    nstate_ = s;
    sbase_ = sbase;
    // ---- memory areas, after all the registers (the commit between ticks copies registers
    // only; the owner core keeps its instances' memories in its own copy of the state)
    std::vector<u64> mbase(N);
    for (u32 u = 0; u < N; ++u) {
        const ProcRec& p = im.procs[im.insts[u].proc];
        mbase[u] = s;
        for (std::size_t w = 0; w < p.mem_init.size(); ++w) {
            t_.write(reg::kInit + static_cast<u32>(s + w), static_cast<u64>(p.mem_init[w]));
            t_.write(reg::kOwn + static_cast<u32>(s + w), core_of[u]);
        }
        s += p.mem_init.size();
    }
    mbase_ = mbase;
    fits(s, E.state_bits, "state words (registers and memories)");
    fits(o, E.out_bits, "output slots");
    for (u32 k = 0; k < nin; ++k) {
        const Type& ty = im.types[im.input_types[k]];
        t_.write(reg::kInput + 2 * k, static_cast<u64>(ty.lo));
        t_.write(reg::kInput + 2 * k + 1, ty.card());
    }
    for (u32 k = 0; k < im.outputs.size(); ++k) {
        const OutRec& out = im.outputs[k];
        t_.write(reg::kOutt + k, u64(core_of[out.inst]) | ((obase[out.inst] + out.out) << 16));
    }
    // ---- job lists, one per core, instances in increasing order (first failure = lowest instance)
    std::ostringstream pl;
    for (u32 c = 0; c < P; ++c) {
        std::vector<u64> job{0};
        u64 count = 0;
        pl << "core " << c << ":";
        for (u32 u = 0; u < N; ++u) {
            if (core_of[u] != c) continue;
            const InstRec& ir = im.insts[u];
            const ProcRec& p = im.procs[ir.proc];
            const u64 R = p.init.size(), I = ir.inputs.size(), O = p.out_names.size(), A = p.assert_names.size();
            fits(R + I, E.arg_bits, "arguments of " + p.name);
            job.push_back(u64(p.step) | (R << 16) | (I << 32) | (O << 48));
            job.push_back(sbase[u] | (obase[u] << 24) | (A << 48));
            fits(p.writes, 10, "memory writes of " + p.name);
            job.push_back(u | (mbase[u] << 16) | (u64(p.writes) << 40));
            for (u64 r = 0; r < R; ++r) job.push_back(sbase[u] + r);
            for (const SourceRec& src : ir.inputs) job.push_back(src.kind == 0 ? src.a : sbase[src.a] + src.b);
            ++count;
            pl << " " << ir.name;
        }
        pl << "\n";
        job[0] = count;
        fits(job.size(), std::min(E.job_bits, 16u), "job words on core " + std::to_string(c));
        for (u32 w = 0; w < job.size(); ++w) t_.write(reg::kJob + (c << 16) + w, job[w]);
    }
    placement_ = split_report + pl.str();
    split_report_ = split_report;
    t_.write(reg::kNstate, nstate_);
    t_.write(reg::kNmem, s - nstate_);
    t_.write(reg::kNin, nin);
    t_.write(reg::kNout, im.outputs.size());
    t_.flush();
    im_ = &im;
}

DeviceRun Device::run(const RunOptions& opt) {
    if (!im_) throw Error("no image loaded");
    DeviceRun r;
    if (opt.ticks == 0 || opt.lanes == 0) return r;
    t_.write(reg::kTicks, opt.ticks);
    t_.write(reg::kLanes, opt.lanes);
    t_.write(reg::kSeed, opt.seed);
    const u64 red0 = t_.read(reg::kReductions);
    auto t0 = std::chrono::steady_clock::now();
    t_.write(reg::kCtrl, 1);
    t_.flush();
    u64 st;
    while (((st = t_.read(reg::kStatus)) & 2) == 0) t_.idle();
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.cycles = t_.read(reg::kCycles);
    r.reductions = t_.read(reg::kReductions) - red0;
    if (st & 4) {
        r.failed = true;
        r.fail_tick = t_.read(reg::kFailTick);
        r.fail_lane = t_.read(reg::kFailLane);
        const u64 info = t_.read(reg::kFailInfo), value = t_.read(reg::kFailValue);
        const u32 u = info & 0xffff, idx = (info >> 16) & 0xffff;
        const bool narrow = (info >> 32) & 1;
        const InstRec& ir = im_->insts.at(u);
        const ProcRec& p = im_->procs[ir.proc];
        if (narrow)
            r.failure = "narrow obligation failed in " + ir.name + ": value " + std::to_string(static_cast<i64>(value));
        else
            r.failure = "assert " + ir.name + "." + (idx < p.assert_names.size() ? p.assert_names[idx] : "?") + " failed";
    } else {
        r.checksum = t_.read(reg::kChecksum);
    }
    return r;
}

i64 Device::state_index(const std::string& inst, const std::string& name) const {
    if (!im_) throw Error("no image loaded");
    for (u32 u = 0; u < im_->insts.size(); ++u) {
        if (im_->insts[u].name != inst) continue;
        const ProcRec& p = im_->procs[im_->insts[u].proc];
        for (std::size_t r = 0; r < p.reg_names.size(); ++r)
            if (p.reg_names[r] == name) return static_cast<i64>(sbase_[u] + r);
        for (std::size_t m = 0; m < p.mem_names.size(); ++m)
            if (p.mem_names[m] == name) return static_cast<i64>(mbase_[u] + p.mem_offset(m));
    }
    return -1;
}

u64 Device::peek(u64 index) { return t_.read(reg::kState + static_cast<u32>(index)); }

void Device::poke(u64 index, u64 value) { t_.write(reg::kState + static_cast<u32>(index), value); }

u64 Device::output(u32 k) { return t_.read(reg::kOutv + k); }

DeviceRun Device::run_more(u64 ticks) {
    if (!im_) throw Error("no image loaded");
    DeviceRun r;
    if (ticks == 0) return r;
    t_.write(reg::kTick, 0);
    t_.write(reg::kTicks, ticks);
    const u64 red0 = t_.read(reg::kReductions);
    auto t0 = std::chrono::steady_clock::now();
    t_.write(reg::kCtrl, 2);
    t_.flush();
    u64 st;
    while (((st = t_.read(reg::kStatus)) & 2) == 0) t_.idle();
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.cycles = t_.read(reg::kCycles);
    r.reductions = t_.read(reg::kReductions) - red0;
    if (st & 4) {
        r.failed = true;
        r.fail_tick = t_.read(reg::kFailTick);
        const u64 info = t_.read(reg::kFailInfo), value = t_.read(reg::kFailValue);
        const u32 u = info & 0xffff, idx = (info >> 16) & 0xffff;
        const InstRec& ir = im_->insts.at(u);
        const ProcRec& p = im_->procs[ir.proc];
        if ((info >> 32) & 1)
            r.failure = "narrow obligation failed in " + ir.name + ": value " + std::to_string(static_cast<i64>(value));
        else
            r.failure = "assert " + ir.name + "." + (idx < p.assert_names.size() ? p.assert_names[idx] : "?") + " failed";
    }
    return r;
}

}  // namespace strachey
