// The replay benchmark on a book of a chosen depth.
//
//   lob_depth_bench <target_depth> [repetitions] [measured]
//
// Generates the same kind of stream as BM_Replay (seed 42) with the generator's target depth
// set to <target_depth>, so depth 10,000 replays BM_Replay's stream on BM_Replay's book. Each
// repetition replays a warm-up that fills the book and churns it onto a fresh book, then times
// <measured> messages with one clock read around the loop. One extra repetition runs first and
// isn't printed: in the hot/cold layout runs the first repetition in a process was the slowest
// in most processes. Prints one line per repetition, then a per-type breakdown from another
// book that reads the clock around every message. That costs more per message, so compare
// those numbers only between builds, never with the mean.
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "Workload.h"

namespace {
using namespace lob;
using Clock = std::chrono::steady_clock;

constexpr std::uint64_t SEED = 42;

// The text as a whole number above 0, or 0 if it isn't one
std::size_t parse_count(const char* text) {
    if (text[0] < '0' || text[0] > '9') {
        return 0;
    }
    char* end = nullptr;
    errno = 0;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (*end != '\0' || errno == ERANGE) {
        return 0;
    }
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t depth = argc > 1 ? parse_count(argv[1]) : 0;
    const std::size_t reps = argc > 2 ? parse_count(argv[2]) : 5;
    const std::size_t measured = argc > 3 ? parse_count(argv[3]) : 1'000'000;
    // The book's slots are 32-bit, and NIL can't be one
    if (argc > 4 || depth == 0 || depth >= NIL - 1 || reps == 0 || measured == 0) {
        std::fprintf(stderr,
                     "usage: %s <target_depth> [repetitions] [measured]\n"
                     "each a whole number above 0\n",
                     argv[0]);
        return 2;
    }
    // The generator stops resting orders once the book holds depth of them, so a book of depth
    // never turns one away. Shallower books get the default size, which makes depth 10,000
    // BM_Replay's book
    const auto max_orders =
        static_cast<std::uint32_t>(std::max<std::size_t>(OrderBook::DEFAULT_MAX_ORDERS, depth));
    // BM_Replay's 100,000 at depth 10,000. Deeper books need about 3.5 x depth messages to
    // fill, so take 5 x depth, which also cancels and refills a good part of the book
    const std::size_t warm_up = std::max<std::size_t>(100'000, 5 * depth);

    const std::vector<bench::Message> messages =
        bench::make_workload(warm_up + measured, SEED, depth, max_orders);

    std::size_t fills = 0;
    auto on_fill = [&fills](const Fill&) { ++fills; };
    auto warmed_up = [&] {
        auto book = std::make_unique<OrderBook>(max_orders);
        for (std::size_t i = 0; i < warm_up; ++i) {
            bench::apply(*book, messages[i], on_fill);
        }
        return book;
    };

    // Repetition 0 is the one that isn't printed. The book is freed at the end of each
    // repetition, after the clock has stopped
    for (std::size_t rep = 0; rep <= reps; ++rep) {
        const std::unique_ptr<OrderBook> book = warmed_up();
        const std::size_t resting = book->size();
        fills = 0;
        const auto start = Clock::now();
        for (std::size_t i = warm_up; i < messages.size(); ++i) {
            bench::apply(*book, messages[i], on_fill);
        }
        const auto stop = Clock::now();
        if (rep == 0) {
            continue;
        }
        const double ns = std::chrono::duration<double, std::nano>(stop - start).count();
        std::printf("depth=%zu resting=%zu rep=%zu ns_per_msg=%.3f fills=%zu\n", depth, resting,
                    rep, ns / static_cast<double>(measured), fills);
    }

    // Per type, from one more fresh book. A resting submit never crosses in this workload, so
    // submits split into those that rest and the IOC ones that take
    std::array<double, 4> total{};
    std::array<std::size_t, 4> count{};
    {
        const std::unique_ptr<OrderBook> book = warmed_up();
        for (std::size_t i = warm_up; i < messages.size(); ++i) {
            const bench::Message& msg = messages[i];
            std::size_t kind = static_cast<std::size_t>(msg.type);  // 0 submit, 1 cancel, 2 modify
            if (msg.type == bench::MsgType::Submit && msg.order.tif == Tif::Ioc) {
                kind = 3;
            }
            const auto start = Clock::now();
            bench::apply(*book, msg, on_fill);
            const auto stop = Clock::now();
            total[kind] += std::chrono::duration<double, std::nano>(stop - start).count();
            ++count[kind];
        }
    }
    const char* names[] = {"rest", "cancel", "modify", "take"};
    for (std::size_t k = 0; k < 4; ++k) {
        std::printf("depth=%zu type=%s share=%.3f timed_ns=%.1f\n", depth, names[k],
                    static_cast<double>(count[k]) / static_cast<double>(measured),
                    count[k] ? total[k] / static_cast<double>(count[k]) : 0.0);
    }
    return 0;
}
