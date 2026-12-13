// The deferral protocol's checks: results, order, and machine-stack depth by
// N, for gate cascades, loops of known types and erased loops. In DEFER the
// stack must not grow with N; in the other modes a gate cascade nests, and
// its depth per waiter is reported. `checks_defer N` caps N (the nested
// baselines overflow the stack long before 1,000,000).
#include "gate.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

std::uintptr_t   g_top = 0, g_low = ~std::uintptr_t(0);
std::vector<int> g_trace; // +id: a protected child started; -id: its parent completed

[[gnu::noinline]] void touch() noexcept {
    char c;
    auto a = reinterpret_cast<std::uintptr_t>(&c);
    if (a < g_low) {
        g_low = a;
    }
}
[[gnu::noinline]] void mark_top() noexcept {
    char c;
    g_top = reinterpret_cast<std::uintptr_t>(&c);
    g_low = g_top;
}
long depth() noexcept { return long(g_top - g_low); }

} // namespace

namespace th {

// Completes inline with set_value_t(), noting where the stack is.
struct leaf {
    int id = 0;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R   rcvr;
        int id;
        TH_INLINE auto start() & noexcept {
            touch();
            if (id != 0) {
                g_trace.push_back(id);
            }
            return later<set_value_t()>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id};
    }
};

// Completes with set_value_t() when the handle it leaves in *slot runs.
struct manual {
    erased_handle* slot;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R              rcvr;
        erased_handle* slot;
        TH_INLINE no_operation start() & noexcept {
            *slot = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), slot};
    }
};

// A root that outlives its start, for operations that complete later.
template <class S>
struct task {
    using sigs = completions_of_t<S, root_env_t<never_stop_token>>;
    using op_t = connect_result_t<S, root_rcvr<sigs>>;

    root_state<sigs> st;
    slot<op_t>       op;

    explicit task(S s) {
        op.emplace_from([&] { return th::connect(std::move(s), root_rcvr<sigs>{&st}); });
    }
    task(task&&) = delete;
    void start() noexcept { th::run(th::start(*op)); }
    bool done() const noexcept { return st.which >= 0; }
};

} // namespace th

using namespace th;

static bool check_gate(int n) {
    serial_gate   g;
    erased_handle finish;
    g_trace.clear();
    mark_top();

    auto parent = [](int i) { return [i] { g_trace.push_back(-i); }; };
    using waiter_t = task<decltype(then(locked(g, leaf{1}), parent(1)))>;

    // The holder: its protected child completes only when finish runs.
    task holder(then(locked(g, manual{&finish}), [] {}));
    holder.start();
    // n waiters, each of whose protected child completes inline once admitted.
    std::vector<std::unique_ptr<waiter_t>> ws;
    for (int i = 1; i <= n; ++i) {
        ws.push_back(std::make_unique<waiter_t>(then(locked(g, leaf{i}), parent(i))));
        ws.back()->start(); // queued
    }
    bool queued = g_trace.empty() && !holder.done();
    th::run(finish); // the holder's child completes: releases cascade

    // Every waiter's child started before the previous holder's parent
    // completed (W before R), and everything ran once.
    std::vector<long> w(n + 2, -1), r(n + 2, -1);
    for (long i = 0; i < long(g_trace.size()); ++i) {
        (g_trace[i] > 0 ? w : r)[std::abs(g_trace[i])] = i;
    }
    bool ok = queued && holder.done() && g.idle() && long(g_trace.size()) == 2L * n;
    for (int i = 1; i <= n; ++i) {
        ok = ok && ws[i - 1]->done() && w[i] >= 0 && r[i] > w[i];
        if (i < n) {
            ok = ok && w[i + 1] < r[i];
        }
    }
    std::printf("gate cascade: %7d waiters, stack %8ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}

// Uncontended: acquire and release with nobody waiting.
static bool check_gate_alone() {
    serial_gate g;
    g_trace.clear();
    task t(then(locked(g, leaf{1}), [] { g_trace.push_back(-1); }));
    t.start();
    bool ok = t.done() && g.idle() && g_trace == std::vector<int>{1, -1};
    std::printf("gate alone: %s\n", ok ? "ok" : "FAIL");
    return ok;
}

// EAGER can't build repeat_until over these children: running each
// completion at once makes the loop's deduced types depend on themselves.
#if TH_MODE != TH_EAGER
// A loop of known types: the child restarted n times.
static bool check_loop(int n) {
    int k = 0;
    mark_top();
    task t(repeat_until(then(leaf{}, [&] { return ++k == n; })));
    t.start();
    bool ok = t.done() && k == n;
    std::printf("typed loop:   %7d trips,   stack %8ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}

// An erased loop: each trip goes through an erased boundary.
static bool check_erased_loop(int n) {
    int k = 0;
    mark_top();
    task t(repeat_until(erase_boundary(then(leaf{}, [&] { return ++k == n; }))));
    t.start();
    bool ok = t.done() && k == n;
    std::printf("erased loop:  %7d trips,   stack %8ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}
#endif

int main(int argc, char** argv) {
    static const char* modes[] = {"EAGER", "ERASED", "TYPED", "VARIANT", "DEFER"};
#ifdef TH_MUSTTAIL
    std::printf("mode %s, guaranteed tail calls\n", modes[TH_MODE]);
#else
    std::printf("mode %s\n", modes[TH_MODE]);
#endif
    long cap = argc > 1 ? std::atol(argv[1]) : 1000000;
    bool ok  = check_gate_alone();
    for (long n : {1L, 1000L, 1000000L}) {
        if (n > cap) {
            break;
        }
        ok = check_gate(int(n)) && ok;
#if TH_MODE != TH_EAGER
        ok = check_loop(int(n)) && ok;
        ok = check_erased_loop(int(n)) && ok;
#endif
    }
    std::printf("defer checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
