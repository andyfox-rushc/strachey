// uart_sim -- the engine system (rtl/strachey_engine_system.v: UART, host link, engine and the
// monitor running the prompt) with its serial pins on a pseudo-terminal. libstracheydev, and a
// person at a terminal, open the pty exactly as they open a board's USB-UART, so the whole path
// runs in simulation.
//
// usage: uart_sim [--max-seconds S]     prints "PTY /dev/pts/N" when ready
// The bit time is the RTL parameter CLKS_PER_BIT (small in simulation).
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <deque>

#include "Vstrachey_engine_system.h"
#include "verilated.h"

#ifndef CLKS_PER_BIT
#define CLKS_PER_BIT 16
#endif

static volatile sig_atomic_t stop_flag = 0;
static void on_signal(int) { stop_flag = 1; }

int main(int argc, char **argv) {
    double max_seconds = 600;
    int cpb = CLKS_PER_BIT;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--max-seconds") && i + 1 < argc) max_seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--clks-per-bit") && i + 1 < argc) cpb = atoi(argv[++i]);
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) { perror("pty"); return 2; }
    struct termios tio;
    tcgetattr(m, &tio);
    cfmakeraw(&tio);
    tcsetattr(m, TCSANOW, &tio);
    fcntl(m, F_SETFL, O_NONBLOCK);
    // keep a slave fd open so the master never sees EOF between client sessions
    int keep = open(ptsname(m), O_RDWR | O_NOCTTY);
    printf("PTY %s\n", ptsname(m));
    fflush(stdout);

    Vstrachey_engine_system *top = new Vstrachey_engine_system;
    auto tick = [&]() {
        top->clk = 0; top->eval();
        top->clk = 1; top->eval();
    };
    top->uart_rxd = 1;
    top->rst = 1;
    for (int i = 0; i < 8; i++) tick();
    top->rst = 0;

    std::deque<unsigned char> to_fpga;
    int tx_bit = -1, tx_cnt = 0;           // host -> FPGA serialiser
    unsigned tx_frame = 0;
    int rx_state = -1, rx_cnt = 0;         // FPGA -> host deserialiser
    unsigned rx_byte = 0;
    long idle = 0;
    unsigned long cycle = 0;
    time_t t_start = time(nullptr);

    while (!stop_flag && difftime(time(nullptr), t_start) < max_seconds) {
        if ((cycle++ & 31) == 0 && to_fpga.size() < 64) {
            unsigned char buf[4096];
            ssize_t n = read(m, buf, sizeof buf);
            if (n > 0) to_fpga.insert(to_fpga.end(), buf, buf + n);
        }

        // serialise host bytes onto uart_rxd (8N1, LSB first)
        if (tx_bit < 0 && !to_fpga.empty()) {
            tx_frame = (1u << 9) | ((unsigned)to_fpga.front() << 1);
            to_fpga.pop_front();
            tx_bit = 0; tx_cnt = cpb;
        }
        if (tx_bit >= 0) {
            top->uart_rxd = (tx_frame >> tx_bit) & 1;
            if (--tx_cnt == 0) { tx_cnt = cpb; if (++tx_bit == 10) tx_bit = -1; }
        } else top->uart_rxd = 1;

        tick();

        // deserialise uart_txd
        int txd = top->uart_txd;
        if (rx_state < 0) {
            if (!txd) { rx_state = 0; rx_cnt = cpb + cpb / 2; rx_byte = 0; }
        } else if (--rx_cnt == 0) {
            if (rx_state < 8) { rx_byte |= (unsigned)txd << rx_state; rx_state++; rx_cnt = cpb; }
            else {
                unsigned char c = (unsigned char)rx_byte;
                if (write(m, &c, 1) != 1) perror("pty write");
                rx_state = -1;
            }
        }

        bool quiet = to_fpga.empty() && tx_bit < 0 && rx_state < 0 && !top->busy;
        idle = quiet ? idle + 1 : 0;
        // Nothing on the line and the engine idle for a while: the monitor is probably waiting at
        // its prompt, so wait for the pty up to 1 ms every 100k cycles rather than spinning. (It
        // may also be computing without line traffic, e.g. a lattice: that costs it a few %.)
        if (idle > 1000000 && idle % 100000 == 0) {
            struct pollfd p = {m, POLLIN, 0};
            if (poll(&p, 1, 1) > 0) idle = 0;
        }
    }
    close(keep);
    delete top;
    return 0;
}
