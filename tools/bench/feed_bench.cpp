// tools/bench/feed_bench.cpp -- how fast hand's terminal model takes pty
// output: each FILE is fed through hand::Term::feed (what the UI thread does
// with every Output) in the slices the reader would ship
// (core/output_slice.hpp), and the time is reported as MB/s. Rendering is not
// in it: this is the part that sets throughput when frames are skipped.
//
//   hand_feed_bench [--cols N] [--rows N] [--reps N] FILE...
//
// Payloads: tools/bench/vtebench_payloads.sh writes vtebench's benchmarks as
// files, at the grid hand gets in tools/bench/vs.sh.
#include <hand/config/config.hpp>
#include <hand/core/output_slice.hpp>
#include <hand/core/term.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
    int cols = 155, rows = 51, reps = 5;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--cols" && i + 1 < argc) cols = std::atoi(argv[++i]);
        else if (a == "--rows" && i + 1 < argc) rows = std::atoi(argv[++i]);
        else if (a == "--reps" && i + 1 < argc) reps = std::atoi(argv[++i]);
        else files.emplace_back(a);
    }
    const hand::Palette pal = hand::palette_of(hand::reference_config());
    for (const auto& f : files) {
        std::ifstream in{f, std::ios::binary};
        const std::string data{std::istreambuf_iterator<char>{in}, {}};
        if (data.empty()) { std::fprintf(stderr, "%s: empty\n", f.c_str()); continue; }
        double best = 1e30;
        for (int r = 0; r < reps; ++r) {
            hand::Term t{cols, rows, pal};
            const auto t0 = std::chrono::steady_clock::now();
            std::string_view rest{data};
            while (!rest.empty()) {
                const std::size_t n = hand::output_slice(rest);
                (void)t.feed(rest.substr(0, n));
                rest.remove_prefix(n);
            }
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
        const auto slash = f.find_last_of('/');
        std::printf("%-32s %8.1f MB/s   %7.2f ms/MiB\n", f.substr(slash == std::string::npos ? 0 : slash + 1).c_str(),
                    static_cast<double>(data.size()) / best / 1e6, best * 1e3 / (static_cast<double>(data.size()) / 1048576.0));
    }
}
