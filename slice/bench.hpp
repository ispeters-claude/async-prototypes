// What bench.cpp and bench_c26.cpp share: the sink a scenario's result goes
// to, and the table of the C++26 baselines' scenarios.
#pragma once
#include <cstddef>

extern volatile int sink;

struct bench_entry {
    const char* name;
    void (*run)();
};
extern const bench_entry c26_entries[];
extern const std::size_t c26_entry_count;
// Builds the baselines' stores, so that the first call doesn't.
void c26_setup();
