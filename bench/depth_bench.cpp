// EXPERIMENT: the replay benchmark on a book of a chosen depth.
//
//   lob_depth_bench <target_depth> [repetitions] [measured]
//
// Generates the same kind of stream as BM_Replay (seed 42) with the generator's target depth
// set to <target_depth>, replays a warm-up that fills the book and churns it, then times
// <measured> messages with one clock read around the loop. Each repetition replays onto a fresh
// book. Prints one line per repetition, then a per-type breakdown from a separate pass that
// reads the clock around every message (that pass costs more per message; compare it only
// across layouts, never with the mean).
#include <algorithm>
#include <array>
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

const char* layout() {
#if defined(LOB_LAYOUT_SPLIT)
    return "SPLIT";
#elif defined(LOB_LAYOUT_SPLIT_SIDE)
    return "SPLIT_SIDE";
#else
    return "FLAT";
#endif
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <target_depth> [repetitions] [measured]\n", argv[0]);
        return 2;
    }
    const std::size_t depth = std::strtoull(argv[1], nullptr, 10);
    const int reps = argc > 2 ? std::atoi(argv[2]) : 5;
    const std::size_t measured = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1'000'000;
    // The default book for the default depth, so depth 10,000 is BM_Replay's book
    const auto max_orders = static_cast<std::uint32_t>(
        std::max<std::size_t>(OrderBook::DEFAULT_MAX_ORDERS, depth + depth / 4));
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

    std::size_t resting = 0;
    for (int r = 0; r < reps; ++r) {
        auto book = warmed_up();
        resting = book->size();
        const auto start = Clock::now();
        for (std::size_t i = warm_up; i < messages.size(); ++i) {
            bench::apply(*book, messages[i], on_fill);
        }
        const auto stop = Clock::now();
        const double ns = std::chrono::duration<double, std::nano>(stop - start).count();
        std::printf("layout=%s depth=%zu resting=%zu rep=%d ns_per_msg=%.3f\n", layout(), depth,
                    resting, r, ns / static_cast<double>(measured));
        book.reset();
    }

    // Per type, from one more fresh book. Submits are split into those that rest without
    // trading and those that take (they cross)
    std::array<double, 4> total{};
    std::array<std::size_t, 4> count{};
    {
        auto book = warmed_up();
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
        std::printf("layout=%s depth=%zu type=%s share=%.3f timed_ns=%.1f\n", layout(), depth,
                    names[k], static_cast<double>(count[k]) / static_cast<double>(measured),
                    count[k] ? total[k] / static_cast<double>(count[k]) : 0.0);
    }
    std::printf("layout=%s depth=%zu fills=%zu\n", layout(), depth, fills);
    return 0;
}
