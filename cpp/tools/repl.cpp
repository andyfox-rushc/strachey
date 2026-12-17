// The host prompt (M1). Its commands are the ones the FPGA-resident monitor will implement in
// M2, so a session transcript means the same on either side.
//
//   load FILE                  load a .sti image (or an .sg graph, compiled on the fly)
//   target host [THREADS]      run on the host graph reducer
//   target device PATH [BAUD]  run on an engine: a board's USB-UART or the simulator's pty
//   run [TICKS [LANES [SEED]]] run, print the checksum (or the first failure)
//   status                     target, image, placement and the last result
//   dump                       the loaded image as text
//   help, quit
#include <unistd.h>

#include <cstdio>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "strachey/device.hpp"
#include "strachey/front.hpp"
#include "strachey/image.hpp"
#include "strachey/reduce.hpp"
#include "strachey/sg.hpp"

using namespace strachey;

namespace {

struct Session {
    std::unique_ptr<Image> image;
    std::string image_path;
    std::unique_ptr<Transport> transport;
    std::unique_ptr<Device> device;
    std::string device_path;
    bool device_loaded = false;
    unsigned threads = 1;
    RunOptions last;
    std::string last_result = "(none)";

    void report(const RunResult& r, const RunOptions& o, const std::string& extra) {
        std::ostringstream m;
        if (r.failed)
            m << "FAILED at tick " << r.fail_tick << " lane " << r.fail_lane << ": " << r.failure;
        else {
            char cs[32];
            std::snprintf(cs, sizeof cs, "%016llx", (unsigned long long)r.checksum);
            m << "checksum " << cs << "  ticks=" << o.ticks << " lanes=" << o.lanes << " seed=" << o.seed << "  "
              << extra;
        }
        last_result = m.str();
        std::cout << last_result << "\n";
    }

    void command(const std::vector<std::string>& w) {
        const std::string& c = w[0];
        if (c == "help") {
            std::cout << "load FILE | target host [THREADS] | target device PATH [BAUD] | run [TICKS [LANES [SEED]]]\n"
                         "status | dump | quit\n";
        } else if (c == "load" && w.size() == 2) {
            const std::string& p = w[1];
            auto ends = [&](const std::string& suf) {
                return p.size() >= suf.size() && p.compare(p.size() - suf.size(), suf.size(), suf) == 0;
            };
            image = std::make_unique<Image>(ends(".strachey") ? compile(front::elaborate_file(p))
                                            : ends(".sg")     ? compile(sg::read_file(p))
                                                              : decode(read_file(p)));
            image_path = p;
            device_loaded = false;
            std::cout << "loaded " << p << ": system " << image->system << ", " << image->insts.size()
                      << " instances, " << image->templates.size() << " templates\n";
            if (device) load_device();
        } else if (c == "target" && w.size() >= 2 && w[1] == "host") {
            device.reset();
            transport.reset();
            device_path.clear();
            threads = w.size() > 2 ? static_cast<unsigned>(std::stoul(w[2])) : 1;
            std::cout << "target: host graph reducer, " << threads << " thread(s)\n";
        } else if (c == "target" && w.size() >= 3 && w[1] == "device") {
            device.reset();
            transport = open_serial(w[2], w.size() > 3 ? static_cast<unsigned>(std::stoul(w[3])) : 115200);
            device = std::make_unique<Device>(*transport);
            device_path = w[2];
            std::cout << "target: engine on " << w[2] << ", " << device->info().ncores << " core(s)\n";
            if (image) load_device();
        } else if (c == "run") {
            if (!image) throw Error("no image: load one first");
            RunOptions o;
            if (w.size() > 1) o.ticks = std::stoull(w[1]);
            if (w.size() > 2) o.lanes = std::stoull(w[2]);
            if (w.size() > 3) o.seed = std::stoull(w[3]);
            o.threads = threads;
            last = o;
            if (device) {
                DeviceRun r = device->run(o);
                report(r, o, "device cores=" + std::to_string(device->info().ncores) + " cycles=" + std::to_string(r.cycles));
            } else {
                RunResult r = run(*image, o);
                report(r, o, "host threads=" + std::to_string(threads));
            }
        } else if (c == "status") {
            std::cout << "target: " << (device ? "engine on " + device_path : "host, " + std::to_string(threads) + " thread(s)")
                      << "\nimage:  " << (image ? image_path + " (system " + image->system + ")" : "(none)") << "\n";
            if (device && device_loaded) std::cout << device->placement();
            std::cout << "last:   " << last_result << "\n";
        } else if (c == "dump") {
            if (!image) throw Error("no image");
            std::cout << dump(*image);
        } else {
            throw Error("unknown command (try help): " + c);
        }
    }

    void load_device() {
        device->load(*image);
        device_loaded = true;
        std::cout << "placed on " << device->info().ncores << " core(s):\n" << device->placement();
    }
};

}  // namespace

int repl() {
    Session s;
    const bool tty = isatty(0);
    std::string line;
    while (true) {
        if (tty) std::cout << "strachey> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream in(line);
        std::vector<std::string> w;
        for (std::string t; in >> t;) w.push_back(t);
        if (w.empty()) continue;
        if (!tty) std::cout << "strachey> " << line << "\n";
        if (w[0] == "quit" || w[0] == "exit") break;
        try {
            s.command(w);
        } catch (const std::exception& e) {
            std::cout << "error: " << e.what() << "\n";
        }
    }
    return 0;
}
