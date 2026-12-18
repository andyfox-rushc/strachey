#include "strachey/reduce.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

namespace strachey {

namespace {

// Per-template layout of an instantiation in the heap: node j occupies words
// [off[j], off[j] + size[j]); word 0 is the head, which is overwritten with an INT atom
// once the node is reduced (update in place).
struct Layout {
    std::vector<u32> off;
    u32 words = 0;
};

Layout layout_of(const Template& tp) {
    Layout L;
    for (auto& n : tp.locals) {
        L.off.push_back(L.words);
        L.words += static_cast<u32>(n.atoms.size());
    }
    return L;
}

struct Failure {
    u64 tick, lane, inst;
    std::string what;
};

class Core {   // one reduction core: a heap and a stack
public:
    Core(const Image& im, const std::vector<Layout>& layouts) : im_(im), layouts_(layouts) {}

    // Instantiate template `t` with `args` and reduce its root tuple; results go to `out`.
    // `mem` is the instance's memory area (read by mrd), as it was at the start of the tick.
    void step(u32 t, const i64* args, const std::vector<i64>& mem, i64* out, bool check, u64& reductions) {
        mem_ = &mem;
        const Template& tp = im_.templates[t];
        const Layout& L = layouts_[t];
        heap_.resize(L.words);
        // instantiate: copy the template, substituting arguments and heap pointers
        for (u32 j = 0; j < tp.locals.size(); ++j) {
            const auto& atoms = tp.locals[j].atoms;
            u64* dst = heap_.data() + L.off[j];
            dst[0] = atoms[0];
            for (std::size_t k = 1; k < atoms.size(); ++k) {
                u64 a = atoms[k];
                switch (atom::tag(a)) {
                case Tag::Arg: dst[k] = atom::integer(args[atom::payload(a)]); break;
                case Tag::Loc: dst[k] = atom::make(Tag::Ptr, L.off[atom::payload(a)]); break;
                default: dst[k] = a;
                }
            }
        }
        // reduce the root tuple's components by demand
        const u32 root = L.off[tp.root];
        const u32 n = static_cast<u32>(atom::payload(heap_[root]));
        for (u32 k = 0; k < n; ++k) out[k] = value(heap_[root + 1 + k], check, reductions);
    }

private:
    i64 value(u64 a, bool check, u64& reductions) {
        if (atom::tag(a) == Tag::Int) return atom::int_value(a);
        reduce(static_cast<u32>(atom::payload(a)), check, reductions);
        return atom::int_value(heap_[atom::payload(a)]);
    }

    // Reduce the node at heap address p to an INT, by an explicit stack (no recursion).
    void reduce(u32 p, bool check, u64& reductions) {
        stack_.clear();
        stack_.push_back(p);
        while (!stack_.empty()) {
            u32 q = stack_.back();
            u64 head = heap_[q];
            if (atom::tag(head) == Tag::Int) { stack_.pop_back(); continue; }
            Op op = atom::pri_op(head);
            int na = arity(op);
            bool ready = true;
            for (int k = 1; k <= na; ++k) {
                u64 a = heap_[q + k];
                if (atom::tag(a) == Tag::Ptr && atom::tag(heap_[atom::payload(a)]) != Tag::Int) {
                    stack_.push_back(static_cast<u32>(atom::payload(a)));
                    ready = false;
                }
            }
            if (!ready) continue;
            i64 x[3] = {0, 0, 0};
            for (int k = 1; k <= na; ++k) {
                u64 a = heap_[q + k];
                x[k - 1] = atom::int_value(atom::tag(a) == Tag::Ptr ? heap_[atom::payload(a)] : a);
            }
            const Type& t = im_.types[atom::pri_type(head)];
            i64 v = op == Op::MRd   ? mem_->at(static_cast<std::size_t>(x[0] + x[1]))
                    : op == Op::Tbl ? im_.table_words.at(static_cast<std::size_t>(x[0] + x[1]))
                                    : apply(op, t, x[0], x[1], x[2]);   // may throw NarrowFailure
            if (check && !t.contains(v)) {
                std::ostringstream m;
                m << "INTERNAL: " << op_name(op) << " produced " << v << " outside " << t.token();
                throw Error(m.str());
            }
            heap_[q] = atom::integer(v);   // update in place
            ++reductions;
            stack_.pop_back();
        }
    }

    const Image& im_;
    const std::vector<Layout>& layouts_;
    std::vector<u64> heap_;
    std::vector<u32> stack_;
    const std::vector<i64>* mem_ = nullptr;
};

}  // namespace

RunResult run(const Image& im, const RunOptions& opt) {
    verify(im);
    const u32 N = static_cast<u32>(im.insts.size());
    const unsigned T = std::max(1u, std::min<unsigned>(opt.threads, std::max<u32>(N, 1)));
    std::vector<Layout> layouts;
    for (auto& tp : im.templates) layouts.push_back(layout_of(tp));

    // per instance: current state, argument and result buffers
    struct Inst {
        std::vector<i64> state, args, res, mem;   // mem: the instance's memory area
        const ProcRec* p;
    };
    std::vector<Inst> insts(N);
    for (u32 u = 0; u < N; ++u) {
        insts[u].p = &im.procs[im.insts[u].proc];
        const Template& tp = im.templates[insts[u].p->step];
        insts[u].state = insts[u].p->init;
        insts[u].mem = insts[u].p->mem_init;
        insts[u].args.resize(tp.arity);
        insts[u].res.resize(atom::payload(tp.locals[tp.root].atoms[0]));
    }
    // static partition of instances over threads (largest templates first, least-loaded thread)
    std::vector<std::vector<u32>> part(T);
    {
        std::vector<u32> order(N);
        for (u32 u = 0; u < N; ++u) order[u] = u;
        auto size = [&](u32 u) { return im.templates[insts[u].p->step].locals.size(); };
        std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return size(a) > size(b); });
        std::vector<std::size_t> load(T, 0);
        for (u32 u : order) {
            unsigned t = static_cast<unsigned>(std::min_element(load.begin(), load.end()) - load.begin());
            part[t].push_back(u);
            load[t] += size(u);
        }
    }

    RunResult res;
    std::mutex mu;
    std::atomic<bool> stop{false};
    std::optional<Failure> fail;
    u64 csum = 0;
    std::atomic<u64> reductions{0};
    std::ostringstream trace;
    std::vector<i64> sysin(im.input_names.size());
    u64 tick = 0, lane = 0;
    bool halt = false;   // written only by the barrier completion, so every worker sees the same value

    auto record = [&](Failure f) {
        std::lock_guard<std::mutex> g(mu);
        if (!fail || std::tie(f.tick, f.inst) < std::tie(fail->tick, fail->inst)) fail = std::move(f);
        stop = true;
    };
    auto draw = [&]() {
        for (std::size_t k = 0; k < sysin.size(); ++k)
            sysin[k] = stimulus(opt.seed, tick, k, lane, im.types[im.input_types[k]]);
    };

    // The serial step between ticks, run by the barrier's completion on one thread while the
    // others wait: every instance has computed its results from the *current* state, so the
    // next state can now be committed (Theorem 4: all instances step simultaneously).
    auto between_ticks = [&]() noexcept {
        if (stop) { halt = true; return; }
        std::vector<i64> outs;
        for (u32 k = 0; k < im.outputs.size(); ++k) {
            const OutRec& o = im.outputs[k];
            const Inst& I = insts[o.inst];
            i64 v = I.res[I.p->reg_names.size() + o.out];
            csum += mix_output(tick, k, lane, v);
            outs.push_back(v);
        }
        if (lane == 0 && tick < opt.trace) {
            trace << "tick " << tick << ":";
            for (std::size_t k = 0; k < sysin.size(); ++k) trace << " " << im.input_names[k] << "=" << sysin[k];
            trace << " |";
            for (std::size_t k = 0; k < outs.size(); ++k) trace << " " << im.outputs[k].name << "=" << outs[k];
            trace << "\n";
        }
        if (lane == 0 && opt.observe && !opt.observe(tick, outs)) { halt = true; return; }
        for (auto& I : insts)
            std::copy(I.res.begin(), I.res.begin() + static_cast<long>(I.p->reg_names.size()), I.state.begin());
        if (++tick == opt.ticks) {   // next lane: an independent copy of the design
            tick = 0;
            ++lane;
            for (auto& I : insts) { I.state = I.p->init; I.mem = I.p->mem_init; }
        }
        draw();
    };
    draw();

    const u64 total = opt.ticks * opt.lanes;
    std::barrier sync(static_cast<std::ptrdiff_t>(T), between_ticks);
    auto worker = [&](unsigned w) {
        Core core(im, layouts);
        u64 red = 0;
        for (u64 g = 0; g < total && !halt; ++g) {
            const u64 t = tick, l = lane;   // stable until the barrier
            for (u32 u : part[w]) {
                Inst& I = insts[u];
                const InstRec& ir = im.insts[u];
                const std::size_t R = I.p->reg_names.size();
                std::copy(I.state.begin(), I.state.end(), I.args.begin());
                for (std::size_t j = 0; j < ir.inputs.size(); ++j) {
                    const SourceRec& s = ir.inputs[j];
                    I.args[R + j] = s.kind == 0 ? sysin[s.a] : insts[s.a].state[s.b];   // registered link
                }
                try {
                    core.step(I.p->step, I.args.data(), I.mem, I.res.data(), opt.check_types, red);
                } catch (const NarrowFailure& nf) {
                    record({t, l, u, "narrow obligation failed in " + ir.name + ": value " + std::to_string(nf.value)});
                    continue;
                } catch (const Error& e) {
                    record({t, l, u, ir.name + ": " + e.what()});
                    continue;
                }
                const std::size_t O = I.p->out_names.size();
                for (std::size_t a = 0; a < I.p->assert_names.size(); ++a)
                    if (!I.res[R + O + a]) record({t, l, u, "assert " + ir.name + "." + I.p->assert_names[a] + " failed"});
                // the memory writes, in order, now that every read of this tick has been made
                // (an instance's memory is its own: no other instance reads it)
                for (std::size_t w = I.res.size() - 4 * std::size_t(I.p->writes); w < I.res.size(); w += 4)
                    if (I.res[w]) I.mem.at(static_cast<std::size_t>(I.res[w + 1] + I.res[w + 2])) = I.res[w + 3];
            }
            sync.arrive_and_wait();
        }
        reductions += red;
    };

    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> pool;
    for (unsigned w = 1; w < T; ++w) pool.emplace_back(worker, w);
    worker(0);
    for (auto& th : pool) th.join();
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    res.checksum = csum;
    res.reductions = reductions;
    res.trace = trace.str();
    if (fail) {
        res.failed = true;
        res.failure = fail->what;
        res.fail_tick = fail->tick;
        res.fail_lane = fail->lane;
    }
    return res;
}

}  // namespace strachey
