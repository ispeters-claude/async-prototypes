// Scenarios to count instructions in, one build per configuration.
//
//   bench SCENARIO N     run SCENARIO N times
//   bench list           print the scenarios' names
//   bench time N         nanoseconds per call of every scenario: the best of
//                        seven runs of N calls
//
// The C++26 baselines' scenarios are bench_c26.cpp's, listed and run after
// these.
//
// cg.sh runs each twice under Callgrind and reports the difference per run.
// The scenarios are scenarios.hpp's; here each run keeps only which
// completion arrived, so that the root's use of the result costs little.
//
// main pins where the stack sits within its page before anything else runs.
// Otherwise the stack's start moves with the length of argv and the
// environment, and with it every string, frame and strand on the machine
// stack. Some of glibc's string functions take a slower path near a page
// boundary, so the same binary's counts moved by up to 18 instructions per
// call depending only on how it was invoked. SLICE_STACK_OFFSET moves the
// pinned offset, to check whether a result depends on it.
#include "bench.hpp"
#include "scenarios.hpp"

#include <alloca.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace scn;

volatile int sink;

template <class S>
TH_INLINE void bench_async(S&& s) {
    run_slice(std::forward<S>(s), [](auto& st) { sink = st.which; });
}
template <class T>
TH_INLINE void bench_sync(T&& r) {
    if constexpr (requires { bool(r); }) {
        sink = bool(r);
    } else {
        sink = int(r.size());
    }
}
#define BENCH_A(expr) bench_async(expr)
#define BENCH_S(expr) bench_sync(expr)

#define X(name, expect, kind, expr) \
    [[gnu::noinline]] void name([[maybe_unused]] world& w) { BENCH_##kind(expr); }
SLICE_SCENARIOS(X)
#undef X

struct entry {
    const char* name;
    void (*run)(world&);
};
#define X(name, expect, kind, expr) {#name, &name},
static const entry entries[] = {SLICE_SCENARIOS(X)};
#undef X

[[gnu::noinline]] int run(int argc, char** argv);

int main(int argc, char** argv) {
#ifndef SLICE_STACK_OFFSET
    #define SLICE_STACK_OFFSET 2048
#endif
    constexpr std::uintptr_t page = 4096, offset = SLICE_STACK_OFFSET;
    auto        at  = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    std::size_t pad = (at - offset) % page;
    auto*       gap = static_cast<volatile char*>(alloca(pad + 1));
    gap[0]          = 0;
    int rc          = run(argc, argv);
    gap[0]          = 1; // used after the call, so it can't be a tail call that drops the gap
    return rc;
}

int run(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "list") == 0) {
        for (const entry& e : entries) {
            std::printf("%s\n", e.name);
        }
        for (std::size_t i = 0; i < c26_entry_count; ++i) {
            std::printf("%s\n", c26_entries[i].name);
        }
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "time") == 0) {
        world w;
        long  n = std::atol(argv[2]);
        for (const entry& e : entries) {
            double best = 1e30;
            for (int r = 0; r < 7; ++r) {
                auto t0 = std::chrono::steady_clock::now();
                for (long i = 0; i < n; ++i) {
                    e.run(w);
                }
                auto t1 = std::chrono::steady_clock::now();
                double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / double(n);
                best      = ns < best ? ns : best;
            }
            std::printf("%-26s %7.2f\n", e.name, best);
        }
        c26_setup();
        for (std::size_t i = 0; i < c26_entry_count; ++i) {
            double best = 1e30;
            for (int r = 0; r < 7; ++r) {
                auto t0 = std::chrono::steady_clock::now();
                for (long j = 0; j < n; ++j) {
                    c26_entries[i].run();
                }
                auto t1 = std::chrono::steady_clock::now();
                double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / double(n);
                best      = ns < best ? ns : best;
            }
            std::printf("%-26s %7.2f\n", c26_entries[i].name, best);
        }
        return 0;
    }
    if (argc != 3) {
        std::fprintf(stderr, "usage: bench SCENARIO N | bench list\n");
        return 2;
    }
    world w;
    long  n = std::atol(argv[2]);
    for (const entry& e : entries) {
        if (std::strcmp(e.name, argv[1]) == 0) {
            for (long i = 0; i < n; ++i) {
                e.run(w);
            }
            return 0;
        }
    }
    for (std::size_t i = 0; i < c26_entry_count; ++i) {
        if (std::strcmp(c26_entries[i].name, argv[1]) == 0) {
            c26_setup();
            for (long j = 0; j < n; ++j) {
                c26_entries[i].run();
            }
            return 0;
        }
    }
    std::fprintf(stderr, "no scenario %s\n", argv[1]);
    return 2;
}
