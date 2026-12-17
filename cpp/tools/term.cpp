// The host side of the FPGA-resident prompt (firmware/prompt.c), over the board's USB-UART or
// the simulator's pseudo-terminal:
//
//   strachey term   PATH [--baud B]                 a terminal for the prompt; Ctrl-] for local
//                                                   commands: put FILE [NAME], quit
//   strachey put    FILE.sti --device PATH [--name N] [--baud B]
//                                                   send an image into the FPGA's image store
//   strachey script FILE --device PATH [--baud B]   run prompt commands, print the transcript
//
// The prompt shares the serial line with the host link (strachey run --device): the link's
// commands are framed with DLE (0x10), so these tools never send that byte.
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "strachey/image.hpp"

using namespace strachey;

namespace {

const char* const kPrompt = "strachey> ";

class Line {
public:
    Line(const std::string& path, unsigned baud) : path_(path) {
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
    }
    ~Line() { if (fd_ >= 0) ::close(fd_); }
    int fd() const { return fd_; }

    void send(const std::string& s) {
        std::size_t off = 0;
        while (off < s.size()) {
            ssize_t n = ::write(fd_, s.data() + off, s.size() - off);
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
                throw Error(path_ + ": write failed: " + std::strerror(errno));
            }
            off += static_cast<std::size_t>(n);
        }
    }
    // Read until `until` has been seen (returned text includes it) or the timeout passes.
    std::string wait_for(const std::string& until, int timeout_ms, const std::string& alt = "") {
        std::string got;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        auto ends = [&](const std::string& t) {
            return !t.empty() && got.size() >= t.size() && got.compare(got.size() - t.size(), t.size(), t) == 0;
        };
        for (;;) {
            if (ends(until) || ends(alt)) return got;
            int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            deadline - std::chrono::steady_clock::now()).count());
            if (left <= 0) {
                if (until.empty()) return got;
                throw Error(path_ + ": no prompt from the FPGA (timeout); got: " + got.substr(got.size() > 200 ? got.size() - 200 : 0));
            }
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, left) > 0) {
                char buf[512];
                ssize_t n = ::read(fd_, buf, sizeof buf);
                if (n > 0) got.append(buf, static_cast<std::size_t>(n));
            }
        }
    }
    // Get a fresh prompt: cancel any half-typed line, ask for a new one.
    void sync(int timeout_ms) {
        send("\x15\r");
        std::string got = wait_for(kPrompt, timeout_ms);
        (void)got;
        wait_for("", 100);    // and drain anything that follows
    }

private:
    std::string path_;
    int fd_ = -1;
};

std::string strip_cr(const std::string& s) {
    std::string o;
    for (char c : s) if (c != '\r') o.push_back(c);
    return o;
}

std::string base64(const std::vector<u8>& b) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    std::size_t i = 0;
    for (; i + 2 < b.size(); i += 3) {
        u32 v = u32(b[i]) << 16 | u32(b[i + 1]) << 8 | b[i + 2];
        o += T[v >> 18]; o += T[(v >> 12) & 63]; o += T[(v >> 6) & 63]; o += T[v & 63];
    }
    if (i < b.size()) {
        u32 v = u32(b[i]) << 16 | (i + 1 < b.size() ? u32(b[i + 1]) << 8 : 0);
        o += T[v >> 18]; o += T[(v >> 12) & 63];
        o += (i + 1 < b.size()) ? T[(v >> 6) & 63] : '=';
        o += '=';
    }
    return o;
}

std::string base_name(const std::string& path) {
    std::string n = path.substr(path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/') + 1);
    auto dot = n.find('.');
    return dot == std::string::npos ? n : n.substr(0, dot);
}

// Upload at a fresh prompt; returns the prompt's report (without the final prompt).
std::string put(Line& line, const std::string& file, std::string name, int timeout_ms) {
    std::vector<u8> bytes = read_file(file);
    decode(bytes);   // refuse locally what the FPGA would refuse
    if (name.empty()) name = base_name(file);
    char head[96];
    std::snprintf(head, sizeof head, "put %s %zu %08x\r", name.c_str(), bytes.size(), crc32(bytes.data(), bytes.size()));
    line.send(head);
    std::string got = line.wait_for("send base64\r\n", timeout_ms, kPrompt);
    if (got.size() >= std::strlen(kPrompt) && got.compare(got.size() - std::strlen(kPrompt), std::string::npos, kPrompt) == 0) {
        std::string r = strip_cr(got.substr(0, got.size() - std::strlen(kPrompt)));   // refused
        auto nl = r.find('\n');
        return nl == std::string::npos ? r : r.substr(nl + 1);
    }
    // Each line end is acknowledged with '.': keep at most 8 lines (< the FPGA's 1 KiB receive
    // FIFO) in flight.
    std::string b = base64(bytes);
    std::size_t sent = 0, acked = 0, lines = (b.size() + 75) / 76;
    std::string after;
    while (acked < lines) {
        while (sent < lines && sent - acked < 8) { line.send(b.substr(sent * 76, 76) + "\r"); ++sent; }
        // One read may hold several acknowledgements (a board sends them in bursts), and after
        // the last one the prompt's report may follow at once.
        std::string r = line.wait_for(".", timeout_ms, kPrompt);
        for (char c : r) {
            if (c == '.' && acked < lines) ++acked;
            else after += c;                   // anything else the prompt said
        }
        if (acked < lines && after.size() >= std::strlen(kPrompt) &&
            after.compare(after.size() - std::strlen(kPrompt), std::string::npos, kPrompt) == 0)
            break;                             // the prompt gave up (and said why)
    }
    got = after;
    if (got.size() < std::strlen(kPrompt) || got.compare(got.size() - std::strlen(kPrompt), std::string::npos, kPrompt) != 0)
        got += line.wait_for(kPrompt, timeout_ms + static_cast<int>(bytes.size()));
    std::string report = strip_cr(got.substr(0, got.size() - std::strlen(kPrompt)));
    while (!report.empty() && (report[0] == '\n' || report[0] == '.')) report.erase(0, 1);
    return report;
}

unsigned parse_baud(int argc, char** argv, int& i) {
    if (i + 1 >= argc) throw Error("--baud needs a value");
    return static_cast<unsigned>(std::stoul(argv[++i]));
}

// ------------------------------------------------------------------ term

struct RawStdin {
    termios saved{};
    bool ok = false;
    RawStdin() {
        if (tcgetattr(0, &saved) == 0) {
            termios t = saved;
            cfmakeraw(&t);
            t.c_oflag |= OPOST | ONLCR;
            tcsetattr(0, TCSANOW, &t);
            ok = true;
        }
    }
    ~RawStdin() { if (ok) tcsetattr(0, TCSANOW, &saved); }
};

// a local command line, typed while stdin is raw
std::string local_line() {
    std::string s;
    std::printf("\r\n(strachey term) ");
    std::fflush(stdout);
    for (;;) {
        char c;
        if (::read(0, &c, 1) != 1) return "quit";
        if (c == '\r' || c == '\n') { std::printf("\r\n"); return s; }
        if (c == 3) { std::printf("^C\r\n"); return ""; }
        if ((c == 127 || c == 8) && !s.empty()) { s.pop_back(); std::printf("\b \b"); }
        else if (c >= 32 && c < 127) { s.push_back(c); std::putchar(c); }
        std::fflush(stdout);
    }
}

int term(const std::string& path, unsigned baud) {
    Line line(path, baud);
    std::printf("strachey term: %s. `exit` (or Ctrl-D) leaves; Ctrl-] for local commands (put FILE [NAME], quit).\n",
                path.c_str());
    std::fflush(stdout);
    RawStdin raw;
    line.send("\r");
    std::string typed;                       // the line being typed, to recognise exit and quit
    for (;;) {
        pollfd p[2] = {{0, POLLIN, 0}, {line.fd(), POLLIN, 0}};
        if (::poll(p, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (p[1].revents & POLLIN) {
            char buf[512];
            ssize_t n = ::read(line.fd(), buf, sizeof buf);
            if (n > 0 && ::write(1, buf, static_cast<std::size_t>(n)) < 0) break;
        }
        if (p[0].revents & POLLIN) {
            char buf[64];
            ssize_t n = ::read(0, buf, sizeof buf);
            if (n <= 0) break;
            std::string out;
            for (ssize_t i = 0; i < n; ++i) {
                char c = buf[i];
                if (c == 0x1d) {                                   // Ctrl-]
                    line.send(out); out.clear();
                    std::string cmd = local_line();
                    std::istringstream ss(cmd);
                    std::string w, file, name;
                    ss >> w;
                    if (w == "quit" || w == "q") { std::printf("\r\n"); return 0; }
                    if (w == "put") {
                        ss >> file >> name;
                        try {
                            line.sync(5000);
                            std::string r = put(line, file, name, 20000);
                            for (char ch : r) { if (ch == '\n') std::putchar('\r'); std::putchar(ch); }
                        } catch (const Error& e) { std::printf("put: %s\r\n", e.what()); }
                        line.send("\r");
                    } else if (!w.empty()) {
                        std::printf("local commands: put FILE [NAME], quit\r\n");
                        line.send("\r");
                    } else line.send("\r");
                    std::fflush(stdout);
                    continue;
                }
                if (c == 0x10) continue;                           // DLE belongs to the host link
                if (c == 4 && typed.empty()) {                     // Ctrl-D on an empty line
                    line.send(out);
                    std::printf("\r\n");
                    return 0;
                }
                if (c == '\r' || c == '\n') {
                    std::string w = typed;
                    while (!w.empty() && w.back() == ' ') w.pop_back();
                    while (!w.empty() && w.front() == ' ') w.erase(0, 1);
                    typed.clear();
                    if (w == "exit" || w == "quit") {              // let the FPGA say goodbye, then leave
                        out.push_back('\r');
                        line.send(out);
                        std::string bye;
                        try { bye = line.wait_for(kPrompt, 500); } catch (const Error&) {}
                        bye = bye.substr(0, bye.size() >= std::strlen(kPrompt) &&
                                                bye.compare(bye.size() - std::strlen(kPrompt), std::string::npos, kPrompt) == 0
                                            ? bye.size() - std::strlen(kPrompt) : bye.size());
                        if (::write(1, bye.data(), bye.size()) < 0) {}
                        return 0;
                    }
                } else if (c == 127 || c == 8) {
                    if (!typed.empty()) typed.pop_back();
                } else if (c == 3 || c == 0x15) {
                    typed.clear();
                } else if (c >= 32 && c < 127) {
                    typed.push_back(c);
                }
                out.push_back(c);
            }
            line.send(out);
        }
    }
    return 0;
}

// ------------------------------------------------------------------ script

// Each line is a prompt command; "!put FILE NAME" uploads; '#' lines are comments (echoed).
int script(const std::string& file, const std::string& path, unsigned baud) {
    std::ifstream in(file);
    if (!in) throw Error("cannot read " + file);
    Line line(path, baud);
    line.sync(20000);
    std::string cmd;
    while (std::getline(in, cmd)) {
        while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == ' ')) cmd.pop_back();
        if (cmd.empty()) continue;
        if (cmd[0] == '#') { std::printf("%s\n", cmd.c_str()); continue; }
        if (cmd.rfind("!put ", 0) == 0) {
            std::istringstream ss(cmd.substr(5));
            std::string f, name;
            ss >> f >> name;
            std::printf("%s%s\n%s", kPrompt, cmd.c_str(), put(line, f, name, 30000).c_str());
            continue;
        }
        line.send(cmd + "\r");
        std::string got = line.wait_for(kPrompt, 600000);
        got = strip_cr(got.substr(0, got.size() - std::strlen(kPrompt)));
        std::printf("%s%s", kPrompt, got.c_str());   // the prompt echoes the command
        std::fflush(stdout);
    }
    return 0;
}

}  // namespace

// argv[1] is term, put or script
int prompt_tool(int argc, char** argv) {
    std::string cmd = argv[1];
    std::string file, device, name;
    unsigned baud = 115200;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--device" && i + 1 < argc) device = argv[++i];
        else if (a == "--name" && i + 1 < argc) name = argv[++i];
        else if (a == "--baud") baud = parse_baud(argc, argv, i);
        else if (file.empty()) file = a;
        else throw Error("unexpected argument " + a);
    }
    if (cmd == "term") {
        if (file.empty()) throw Error("usage: strachey term PATH [--baud B]");
        return term(file, baud);
    }
    if (file.empty() || device.empty()) throw Error("usage: strachey " + cmd + " FILE --device PATH");
    if (cmd == "put") {
        Line line(device, baud);
        line.sync(20000);
        std::printf("%s", put(line, file, name, 30000).c_str());
        return 0;
    }
    return script(file, device, baud);
}
