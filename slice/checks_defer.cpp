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
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            touch();
            if (id != 0) {
                g_trace.push_back(id);
            }
            return later<set_value_t()>(rcvr TH_AND_PASS);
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
        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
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
    void start() noexcept { th::run_start(*op); }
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

namespace th {

// Completes inline with set_value_t(int), or set_stopped_t() if v < 0.
struct vleaf {
    int id = 0;
    int v  = 0;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int), set_stopped_t()>();
    }
    template <class R>
    struct op {
        R   rcvr;
        int id, v;
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            touch();
            g_trace.push_back(id);
            return either(
                v >= 0,
                [this TH_AND_CAPTURE] TH_BRANCH {
                    construct_payload<set_value_t(int)>(
                        destination_of<R, set_value_t(int)>(rcvr), v);
                    return later<set_value_t(int)>(rcvr TH_AND_PASS);
                },
                [this TH_AND_CAPTURE] TH_BRANCH {
                    return later<set_stopped_t()>(rcvr TH_AND_PASS);
                });
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id, v};
    }
};

} // namespace th

#if TH_MODE != TH_EAGER && TH_MODE != TH_SLOT // EAGER: see check_loop; SLOT: unwritten
// A 10-child when_all, run n times by a loop of known types: every child
// starts once per trip, and the stack doesn't grow with n.
static bool check_when_all(int n) {
    int k = 0;
    g_trace.clear();
    mark_top();
    task t(repeat_until(then(when_all(leaf{1}, leaf{2}, leaf{3}, leaf{4}, leaf{5}, leaf{6},
                                      leaf{7}, leaf{8}, leaf{9}, leaf{10}),
                             [&] { return ++k == n; })));
    t.start();
    bool ok = t.done() && k == n && long(g_trace.size()) == 10L * n;
    for (long i = 0; ok && i < long(g_trace.size()); ++i) {
        ok = g_trace[i] == int(i % 10) + 1; // each trip starts the children in order
    }
    std::printf("when_all x10: %7d trips,   stack %8ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}
#endif

#if TH_MODE != TH_EAGER // see check_loop
// Loops inside loops, and two loops of one type in sequence, each of whose
// children completes inline or (through an erased boundary) doesn't: n laps of
// the outer loop, three of each inner one, the second inner loop starting
// inside the first's completion.
template <class Make>
static bool check_nested(const char* name, int n, Make make) {
    int laps = 0, inner = 0, i = 0;
    mark_top();
    run_root(repeat_until(then(let_value(then(make(inner, i), [] { return 0; }),
                                         [&](int&) noexcept { return make(inner, i); }),
                               [&]() noexcept { return ++laps == n; })),
             [](auto&) {});
    bool ok = laps == n && inner == 6 * n && depth() < 65536;
    std::printf("%s: %7d laps,    stack %8ld B: %s\n",
                name,
                n,
                long(depth()),
                ok ? "ok" : "FAIL");
    return ok;
}
static bool check_nested_loops(int n) {
    auto last = [](int& count, int& i) {
        return [&]() noexcept {
            ++count;
            return ++i % 3 == 0;
        };
    };
    bool ok = check_nested("inner typed ", n, [=](int& c, int& i) {
        return repeat_until(then(leaf{0}, last(c, i)));
    });
    ok      = check_nested("inner erased",
                      n,
                      [=](int& c, int& i) {
                          return repeat_until(erase_boundary(then(leaf{0}, last(c, i))));
                      }) &&
         ok;
    return check_nested("outer erased",
                        n,
                        [=](int& c, int& i) {
                            return erase_boundary(
                                repeat_until(then(leaf{0}, last(c, i))));
                        }) &&
           ok;
}
#endif

#if TH_MODE != TH_SLOT // unwritten
// when_any: the first child to complete with a value wins.
static bool check_when_any() {
    bool ok = true;
    {
        // Child 1 wins inline: in every mode the later children aren't started.
        g_trace.clear();
        task t(when_any(vleaf{1, 41}, vleaf{2, 7}, vleaf{3, 8}));
        t.start();
        bool r = t.done() && t.st.template has<set_value_t(int)>() &&
                 t.st.template get<set_value_t(int)>() == 41 && g_trace == std::vector<int>{1};
        std::printf("when_any, first wins inline: %s\n", r ? "ok" : "FAIL");
        ok = ok && r;
    }
    {
        // Child 1 stops, child 2 wins: child 3 isn't started.
        g_trace.clear();
        task t(when_any(vleaf{1, -1}, vleaf{2, 42}, vleaf{3, 8}));
        t.start();
        bool r = t.done() && t.st.template has<set_value_t(int)>() &&
                 t.st.template get<set_value_t(int)>() == 42 &&
                 g_trace == std::vector<int>{1, 2};
        std::printf("when_any, second wins: %s\n", r ? "ok" : "FAIL");
        ok = ok && r;
    }
    {
        // Every child stops: when_any stops.
        g_trace.clear();
        task t(when_any(vleaf{1, -1}, vleaf{2, -1}));
        t.start();
        bool r = t.done() && t.st.template has<set_stopped_t()>() &&
                 g_trace == std::vector<int>{1, 2};
        std::printf("when_any, all stop: %s\n", r ? "ok" : "FAIL");
        ok = ok && r;
    }
    return ok;
}

#endif

int main(int argc, char** argv) {
    static const char* modes[] = {"EAGER", "ERASED", "TYPED", "VARIANT", "DEFER", "SLOT"};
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
        ok = check_nested_loops(int(n)) && ok;
#endif
    }
#if TH_MODE != TH_SLOT
    ok = check_when_any() && ok;
#endif
#if TH_MODE != TH_EAGER && TH_MODE != TH_SLOT
    for (long n : {1L, 1000L, 1000000L}) {
        if (n <= cap) {
            ok = check_when_all(int(n)) && ok;
        }
    }
#endif
    std::printf("defer checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
