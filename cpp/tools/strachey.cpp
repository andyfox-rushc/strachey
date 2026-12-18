// strachey: the host tool.
//
//   strachey compile  x.sg  -o x.sti          SG -> portable image
//   strachey dump     x.sti                   canonical text form of an image
//   strachey run      x.sti [options]         reduce on the host, print the checksum
//   strachey run      x.sti --device PATH     run on an engine (board USB-UART or simulator pty)
//   strachey repl                             interactive prompt (load, target, run, status, ...)
//   strachey term     PATH                    a terminal for the FPGA-resident prompt
//   strachey put      x.sti --device PATH     send an image into the FPGA's image store
//   strachey script   cmds --device PATH      run prompt commands on the FPGA, print the transcript
//   strachey decompose x.sg --inst u --by 7,11,13 -o y.sg
//                                             parallel decomposition by congruences (spec §5)
//   strachey prove    x.sti [--bmc K] [--induction K] [--emit FILE] [--z3 PATH]
//                                             asserts and narrow obligations, by Z3 (M2)
//   strachey sg       x.sg                    parse and re-print SG
//   strachey repr     x.strachey [--top T]    representations and widths (declared or chosen)
//   strachey verilog  a.v ... --top T [-o x.strachey] [--harness tb.cpp]
//                                             an HDL design, through Yosys, as Strachey source (M7)
//   strachey ranges   x.strachey|x.sg [--top T] [--abstract] [-o y.sg]
//                                             range recovery and re-representation (M7)
//   strachey split    x.sti [--locals N] [--args N] [--pieces K] [-o y.sti]
//                                             cut large processes into pieces that fit (M7)
//
// Run options: --ticks N --lanes N --seed N --threads N --check --trace N
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <chrono>
#include <thread>

#include "strachey/decompose.hpp"
#include "strachey/encode.hpp"
#include "strachey/hdl.hpp"
#include "strachey/ranges.hpp"
#include "strachey/split.hpp"
#include "strachey/tabulate.hpp"
#include "strachey/device.hpp"
#include "strachey/image.hpp"
#include "strachey/reduce.hpp"
#include "strachey/front.hpp"
#include "strachey/sg.hpp"
#include "strachey/smt.hpp"

using namespace strachey;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: strachey compile x.strachey|x.sg [--top T] [--ranges] [--encode] [--tabulate] [-o x.sti]\n"
                 "       strachey ranges x.strachey|x.sg [--top T] [--abstract] [-o y.sg]\n"
                 "       strachey sg x.strachey|x.sg [--top T]      print the core graph\n"
                 "       strachey dump x.sti\n"
                 "       strachey repr x.strachey [--top T]      representations and widths\n"
                 "       strachey decompose x.sg --inst U --by D1,D2,... [-o y.sg]\n"
                 "       strachey encode x.strachey|x.sg [--top T] [--as binary|gray|onehot] [-o y.sg] [--miter P -o m.sg]\n"
                 "       strachey tabulate x.strachey|x.sg [--top T] [--max W] [--budget W] [-o y.sg] [--miter P -o m.sg]\n"
                 "       strachey run x.sti [--ticks N] [--lanes N] [--seed N] [--threads N|auto] [--check] [--trace N]\n"
                 "       strachey run x.sti --device PATH [--baud B] [--pieces K] [--ticks N] [--lanes N] [--seed N]\n"
                 "       strachey stream x.sti [--ticks MAX] [--device PATH [--baud B]] [--seed N] [-o words.txt]\n"
                 "       strachey split x.sti|x.strachey [--locals N] [--args N] [--pieces K] [-o y.sti]\n"
                 "       strachey prove x.sti [--bmc K] [--induction K] [--timeout S] [--emit FILE] [--z3 PATH]\n"
                 "       strachey verilog|vhdl a.v ... --top T [-P name=value] [--tie input=value] [-o x.strachey]\n"
                 "                [--harness tb.cpp] [--json netlist.json] [--yosys PATH]\n"
                 "       strachey repl\n"
                 "       strachey term PATH [--baud B]\n"
                 "       strachey put x.sti --device PATH [--name N] [--baud B]\n"
                 "       strachey script FILE --device PATH [--baud B]\n");
    return 2;
}

bool ends_with(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

std::string g_top;   // --top for .strachey sources

sg::Design design(const std::string& path) {
    if (ends_with(path, ".strachey")) return front::elaborate_file(path, g_top);
    return sg::read_file(path);
}

Image load(const std::string& path) {
    if (ends_with(path, ".sg") || ends_with(path, ".strachey")) return compile(design(path));
    return decode(read_file(path));
}

}  // namespace

int repl();                              // repl.cpp
int prompt_tool(int argc, char** argv);  // term.cpp: term, put, script

int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "repl")) return repl();
    if (argc < 3) return usage();
    if (!std::strcmp(argv[1], "term") || !std::strcmp(argv[1], "put") || !std::strcmp(argv[1], "script")) {
        try {
            return prompt_tool(argc, argv);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "strachey %s: %s\n", argv[1], e.what());
            return 1;
        }
    }
    std::string cmd = argv[1], file = argv[2];
    // --top T applies to any command reading a .strachey source
    std::vector<char*> args(argv, argv + argc);
    for (std::size_t i = 3; i + 1 < args.size(); ++i)
        if (!std::strcmp(args[i], "--top")) {
            g_top = args[i + 1];
            args.erase(args.begin() + i, args.begin() + i + 2);
            break;
        }
    argc = int(args.size());
    argv = args.data();
    try {
        if (cmd == "compile") {
            std::string out;
            bool tab = false, enc = false, rng = false;
            for (int i = 3; i < argc; ++i)
                if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
                else if (!std::strcmp(argv[i], "--ranges")) rng = true;
                else if (!std::strcmp(argv[i], "--tabulate")) tab = true;
                else if (!std::strcmp(argv[i], "--encode")) enc = true;
                else return usage();
            if (out.empty()) out = file.substr(0, file.rfind('.')) + ".sti";
            sg::Design dsg = design(file);
            if (rng) {   // range recovery first: encode then sees the symbols, tabulate the ranges
                RangesResult r = ranges(dsg);
                std::fprintf(stderr, "%s", r.report.c_str());
                dsg = std::move(r.design);
            }
            if (enc) {   // state assignment first: tabulation then sees the codes
                EncodeResult r = encode(dsg);
                std::fprintf(stderr, "%s", r.report.c_str());
                dsg = std::move(r.design);
            }
            if (tab) {
                TabulateResult r = tabulate(dsg);
                std::fprintf(stderr, "%s", r.report.c_str());
                dsg = std::move(r.design);
            }
            auto bytes = encode(compile(dsg));
            write_file(out, bytes);
            std::printf("wrote %s (%zu bytes)\n", out.c_str(), bytes.size());
        } else if (cmd == "dump") {
            std::cout << dump(load(file));
        } else if (cmd == "run") {
            RunOptions o;
            std::string device;
            unsigned baud = 115200, pieces = 1;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                auto num = [&]() -> u64 {
                    if (i + 1 >= argc) throw Error("missing value for " + a);
                    return std::stoull(argv[++i]);
                };
                if (a == "--ticks") o.ticks = num();
                else if (a == "--lanes") o.lanes = num();
                else if (a == "--seed") o.seed = num();
                else if (a == "--trace") o.trace = num();
                else if (a == "--check") o.check_types = true;
                else if (a == "--device" && i + 1 < argc) device = argv[++i];
                else if (a == "--baud") baud = static_cast<unsigned>(num());
                else if (a == "--pieces") pieces = static_cast<unsigned>(num());
                else if (a == "--threads") {
                    if (i + 1 < argc && !std::strcmp(argv[i + 1], "auto")) { ++i; o.threads = std::thread::hardware_concurrency(); }
                    else o.threads = static_cast<unsigned>(num());
                } else return usage();
            }
            Image im = load(file);
            if (!device.empty()) {
                auto t = open_serial(device, baud);
                Device dev(*t);
                dev.load(im, pieces);
                std::fprintf(stderr, "%s", dev.split_report().c_str());
                DeviceRun r = dev.run(o);
                if (r.failed) {
                    std::printf("FAILED at tick %llu lane %llu: %s\n", (unsigned long long)r.fail_tick,
                                (unsigned long long)r.fail_lane, r.failure.c_str());
                    return 1;
                }
                std::printf("checksum %016llx  ticks=%llu lanes=%llu seed=%llu  device=%s cores=%llu  "
                            "reductions=%llu  cycles=%llu  %.3fs\n",
                            (unsigned long long)r.checksum, (unsigned long long)o.ticks, (unsigned long long)o.lanes,
                            (unsigned long long)o.seed, device.c_str(), (unsigned long long)dev.info().ncores,
                            (unsigned long long)r.reductions, (unsigned long long)r.cycles, r.seconds);
                return 0;
            }
            RunResult r = run(im, o);
            std::cout << r.trace;
            if (r.failed) {
                std::printf("FAILED at tick %llu lane %llu: %s\n", (unsigned long long)r.fail_tick,
                            (unsigned long long)r.fail_lane, r.failure.c_str());
                return 1;
            }
            std::printf("checksum %016llx  ticks=%llu lanes=%llu seed=%llu  threads=%u  reductions=%llu  %.3fs\n",
                        (unsigned long long)r.checksum, (unsigned long long)o.ticks, (unsigned long long)o.lanes,
                        (unsigned long long)o.seed, o.threads, (unsigned long long)r.reductions, r.seconds);
        } else if (cmd == "stream") {
            // M8: the words a design emits on its output `w` (0: none), e.g. a SAT design's proof
            // (sat/cnf2strachey.py). On the host every tick's outputs are observed. On an engine
            // the run goes in chunks of at most R ticks: the design also writes each word into
            // its memory `ring` (R words) and counts them in its register `pw`, and between
            // chunks the host reads the new words through the state vector (region 10).
            RunOptions o;
            o.ticks = 100000000;
            std::string device, out;
            unsigned baud = 115200;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                auto num = [&]() -> u64 {
                    if (i + 1 >= argc) throw Error("missing value for " + a);
                    return std::stoull(argv[++i]);
                };
                if (a == "--ticks") o.ticks = num();
                else if (a == "--seed") o.seed = num();
                else if (a == "--device" && i + 1 < argc) device = argv[++i];
                else if (a == "--baud") baud = static_cast<unsigned>(num());
                else if (a == "-o" && i + 1 < argc) out = argv[++i];
                else return usage();
            }
            Image im = load(file);
            int wk = -1;
            for (std::size_t k = 0; k < im.outputs.size(); ++k)
                if (im.outputs[k].name == "w") wk = static_cast<int>(k);
            if (wk < 0) throw Error("the design has no output w");
            std::FILE* f = out.empty() ? stdout : std::fopen(out.c_str(), "w");
            if (!f) throw Error("cannot write " + out);
            u64 nwords = 0, ticks = 0;
            std::string failure;
            auto t0 = std::chrono::steady_clock::now();
            if (device.empty()) {
                o.observe = [&](u64 tick, const std::vector<i64>& outs) {
                    ticks = tick + 1;
                    if (outs[wk]) { std::fprintf(f, "%lld\n", static_cast<long long>(outs[wk])); ++nwords; }
                    return true;
                };
                RunResult r = run(im, o);
                if (r.failed) { failure = r.failure; ticks = r.fail_tick; }
            } else {
                auto t = open_serial(device, baud);
                Device dev(*t);
                dev.load(im);
                const OutRec& ow = im.outputs[wk];
                const std::string inst = dev.image().insts.at(ow.inst).name;
                const ProcRec& p = dev.image().procs[dev.image().insts.at(ow.inst).proc];
                const i64 ring = dev.state_index(inst, "ring"), pw = dev.state_index(inst, "pw");
                if (ring < 0 || pw < 0) throw Error("instance " + inst + " has no memory ring or register pw");
                u64 R = 0;
                for (std::size_t m = 0; m < p.mem_names.size(); ++m)
                    if (p.mem_names[m] == "ring") R = p.mem_sizes[m];
                u64 seen = 0;
                RunOptions c = o;
                c.ticks = std::min<u64>(R, o.ticks);
                c.lanes = 1;
                DeviceRun r = dev.run(c);
                for (;;) {
                    const u64 n = dev.peek(static_cast<u64>(pw));
                    if (n - seen > R) throw Error("the ring overflowed");
                    for (; seen < n; ++seen) {
                        const i64 v = static_cast<i64>(dev.peek(static_cast<u64>(ring) + seen % R));
                        std::fprintf(f, "%lld\n", static_cast<long long>(v));
                        ++nwords;
                    }
                    if (r.failed) { failure = r.failure; ticks += r.fail_tick; break; }
                    ticks += c.ticks;
                    if (ticks >= o.ticks) break;
                    c.ticks = std::min<u64>(R, o.ticks - ticks);
                    r = dev.run_more(c.ticks);
                }
            }
            if (f != stdout) std::fclose(f);
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "stream: %llu words in %llu ticks, %.3fs%s%s\n", (unsigned long long)nwords,
                         (unsigned long long)ticks, secs, failure.empty() ? "" : "; stopped: ", failure.c_str());
        } else if (cmd == "split") {
            SplitOptions so;
            std::string out;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                auto num = [&]() -> u32 {
                    if (i + 1 >= argc) throw Error("missing value for " + a);
                    return static_cast<u32>(std::stoul(argv[++i]));
                };
                if (a == "--locals") so.max_locals = num();
                else if (a == "--args") so.max_args = num();
                else if (a == "--pieces") so.pieces = num();
                else if (a == "-o" && i + 1 < argc) out = argv[++i];
                else return usage();
            }
            if (out.empty()) out = file.substr(0, file.rfind('.')) + "_split.sti";
            SplitResult r = split(load(file), so);
            std::fprintf(stderr, "%s", r.changed ? r.report.c_str() : "split: every process fits; unchanged\n");
            auto bytes = encode(r.image);
            write_file(out, bytes);
            std::printf("wrote %s (%zu bytes)\n", out.c_str(), bytes.size());
        } else if (cmd == "decompose") {
            std::string inst, out;
            std::vector<i64> by;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (i + 1 >= argc) return usage();
                if (a == "--inst") inst = argv[++i];
                else if (a == "-o") out = argv[++i];
                else if (a == "--by") {
                    std::string list = argv[++i];
                    for (std::size_t p = 0; p <= list.size();) {
                        std::size_t c = list.find(',', p);
                        if (c == std::string::npos) c = list.size();
                        by.push_back(std::stoll(list.substr(p, c - p)));
                        p = c + 1;
                    }
                } else return usage();
            }
            if (inst.empty() || by.empty()) return usage();
            DecomposeResult r = decompose(sg::read_file(file), inst, by);
            std::string text;
            std::istringstream cs(r.certificate);
            for (std::string line; std::getline(cs, line);) text += "# " + line + "\n";
            text += sg::write(r.design);
            if (out.empty()) std::cout << text;
            else {
                std::ofstream f(out);
                f << text;
                std::fprintf(stderr, "%s", r.certificate.c_str());
                std::fprintf(stderr, "wrote %s\n", out.c_str());
            }
        } else if (cmd == "verilog" || cmd == "vhdl") {
            std::vector<std::string> files{file};
            std::map<std::string, std::string> params;
            hdl::Options o;
            std::string out, tb, json, yosys = std::getenv("STRACHEY_YOSYS") ? std::getenv("STRACHEY_YOSYS") : "yosys";
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                auto kv = [&](const std::string& t) {
                    auto eq = t.find('=');
                    if (eq == std::string::npos) throw Error(a + " " + t + ": expected name=value");
                    return std::make_pair(t.substr(0, eq), t.substr(eq + 1));
                };
                if (a[0] != '-') { files.push_back(a); continue; }
                if (i + 1 >= argc) return usage();
                if (a == "-P") { auto [k, v] = kv(argv[++i]); params[k] = v; }
                else if (a == "--tie") { auto [k, v] = kv(argv[++i]); o.tie[k] = std::stoll(v, nullptr, 0); }
                else if (a == "-o") out = argv[++i];
                else if (a == "--harness") tb = argv[++i];
                else if (a == "--json") json = argv[++i];
                else if (a == "--yosys") yosys = argv[++i];
                else if (a == "--name") o.name = argv[++i];
                else return usage();
            }
            if (g_top.empty()) throw Error(cmd + ": --top names the top module");
            if (json.empty()) {   // run Yosys
                json = (std::filesystem::temp_directory_path() / ("strachey_hdl_" + std::to_string(::getpid()) + ".json")).string();
                std::string script = hdl::yosys_script(files, g_top, params, json, cmd == "vhdl");
                std::string log = json + ".log";
                std::string call = yosys + " -q -l " + log + " -p '" + script + "' > /dev/null 2>&1";
                if (std::system(call.c_str()) != 0) {
                    std::ifstream lf(log);
                    std::string tail((std::istreambuf_iterator<char>(lf)), std::istreambuf_iterator<char>());
                    if (tail.size() > 3000) tail = tail.substr(tail.size() - 3000);
                    throw Error("yosys failed:\n" + tail);
                }
                std::filesystem::remove(log);
            }
            std::ifstream jf(json);
            if (!jf) throw Error("cannot read " + json);
            std::string jtext((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
            hdl::Translation t = hdl::translate(jtext, g_top, o);
            std::fprintf(stderr, "%s\n", t.report.c_str());
            if (out.empty()) std::cout << t.source;
            else {
                std::ofstream f(out);
                f << t.source;
                std::fprintf(stderr, "wrote %s\n", out.c_str());
            }
            if (!tb.empty()) {
                std::ofstream f(tb);
                f << hdl::harness(t, g_top);
                std::fprintf(stderr, "wrote %s (Verilator harness for the original RTL)\n", tb.c_str());
            }
        } else if (cmd == "ranges") {
            RangesOptions o;
            std::string out;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (a == "--abstract") o.symbolic = false;
                else if (a == "-o" && i + 1 < argc) out = argv[++i];
                else return usage();
            }
            RangesResult r = ranges(design(file), o);
            std::fprintf(stderr, "%s", r.report.c_str());
            if (!out.empty()) {
                std::ofstream f(out);
                std::istringstream cs(r.report);
                for (std::string line; std::getline(cs, line);) f << "# " << line << "\n";
                f << sg::write(r.design);
                std::fprintf(stderr, "wrote %s\n", out.c_str());
            }
        } else if (cmd == "encode") {
            EncodeOptions o;
            std::string out, mit;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (i + 1 >= argc) return usage();
                if (a == "--as") o.force = argv[++i];
                else if (a == "--miter") mit = argv[++i];
                else if (a == "-o") out = argv[++i];
                else return usage();
            }
            sg::Design d0 = design(file);
            EncodeResult r = encode(d0, o);
            std::string text;
            if (!mit.empty()) {
                auto it = r.decoders.find(mit);
                sg::Design m = miter(d0.proc(mit), r.design.proc(mit),
                                     it == r.decoders.end() ? std::map<std::size_t, std::vector<i64>>{} : it->second);
                text = sg::write(m);
            } else {
                std::istringstream cs(r.report);
                for (std::string line; std::getline(cs, line);) text += "# " + line + "\n";
                text += sg::write(r.design);
            }
            std::fprintf(stderr, "%s", r.report.c_str());
            if (out.empty()) std::cout << text;
            else {
                std::ofstream f(out);
                f << text;
                std::fprintf(stderr, "wrote %s\n", out.c_str());
            }
        } else if (cmd == "tabulate") {
            TabulateOptions o;
            std::string out, mit;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (i + 1 >= argc) return usage();
                if (a == "--max") o.max_words = std::stoull(argv[++i]);
                else if (a == "--budget") o.budget = std::stoull(argv[++i]);
                else if (a == "--miter") mit = argv[++i];
                else if (a == "-o") out = argv[++i];
                else return usage();
            }
            sg::Design d0 = design(file);
            TabulateResult r = tabulate(d0, o);
            std::string text;
            if (!mit.empty()) {   // the process before and after, side by side, for `strachey prove`
                sg::Design m = miter(d0.proc(mit), r.design.proc(mit));
                text = sg::write(m);
            } else {
                std::istringstream cs(r.report);
                for (std::string line; std::getline(cs, line);) text += "# " + line + "\n";
                text += sg::write(r.design);
            }
            std::fprintf(stderr, "%s", r.report.c_str());
            if (out.empty()) std::cout << text;
            else {
                std::ofstream f(out);
                f << text;
                std::fprintf(stderr, "wrote %s\n", out.c_str());
            }
        } else if (cmd == "prove") {
            unsigned bmc_k = 0, ind_k = 0;
            std::string z3 = "z3", emit;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                auto next = [&]() -> std::string {
                    if (i + 1 >= argc) throw Error(a + " needs a value");
                    return argv[++i];
                };
                if (a == "--bmc") bmc_k = std::stoul(next());
                else if (a == "--induction") ind_k = std::stoul(next());
                else if (a == "--z3") z3 = next();
                else if (a == "--emit") emit = next();
                else if (a == "--timeout") smt::set_timeout(std::stoul(next()));
                else throw Error("unknown option " + a);
            }
            if (!bmc_k && !ind_k) ind_k = 8;
            Image im = load(file);
            if (!emit.empty()) {
                std::ofstream f(emit);
                f << smt::unroll(im, bmc_k ? bmc_k - 1 : ind_k, true)
                  << "(assert (or false";
                for (unsigned t = 0; t < (bmc_k ? bmc_k : ind_k + 1); ++t) f << " bad_" << t;
                f << "))\n(check-sat)\n";
                std::fprintf(stderr, "wrote %s (SMT-LIB: is some tick bad?)\n", emit.c_str());
            }
            smt::Result r = ind_k ? smt::induction(im, ind_k, z3) : smt::bmc(im, bmc_k, z3);
            if (ind_k && bmc_k && r.status == smt::Result::Unknown) r = smt::bmc(im, bmc_k, z3);
            std::cout << im.system << ": " << smt::report(im, r);
            return r.status == smt::Result::Failed ? 3 : 0;
        } else if (cmd == "sg") {
            std::cout << sg::write(design(file));
        } else if (cmd == "repr") {
            std::ifstream f(file, std::ios::binary);
            if (!f) throw Error("cannot open " + file);
            std::stringstream ss;
            ss << f.rdbuf();
            std::cout << front::representations(ss.str(), g_top);
        } else {
            return usage();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "strachey: %s\n", e.what());
        return 1;
    }
    return 0;
}
