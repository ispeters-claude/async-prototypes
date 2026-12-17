// The misuse table: small algorithms, each with one mistake, written for
// returned handles (DEFER) and for leaving the successor with the driver
// (SLOT). misuse.sh builds each and reports the first thing that catches it.
//
//   misuse N    runs it N deep or long; prints what happened and the depth
//
// MISTAKE:
//   0   none (the loop and the gate, written correctly)
//   11  a loop starts its next lap by a call, from its child's completion
//   12  the same, and runs what the start hands back (DEFER; as 11 in SLOT)
//   13  a gate's release calls the next waiter instead of deferring it
//   21  one branch of a completion forgets its successor
//   22  a completion makes the right call, and drops what it returns
//   23  one branch says that nothing follows, when something does
//   24  a completion goes into a variable that nothing returns
//   31  a step names two successors, both typed
//   32  a step names two successors, both erased
//   41  a launcher ignores what its first child leaves; both leave something
//   42  the same, where only the first does
//   43  a launcher keeps what each start returns in one variable
//   51  a loop runs each lap on a driver of its own
//   61  an operation touches itself after handing over its successor
//   63  a step returns what starting a local operation returned
//   64  a step completes while it holds a lock that its successor takes
//   71  a step in the middle takes no deferrer, and passes none
//   72  it takes one, but not the loops it's inside of
//   73  it passes a new driver_ref, without them
//   74  an erased function doesn't pass the deferrer on (DEFER)
#include "gate.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <vector>

#ifndef MISTAKE
    #define MISTAKE 0
#endif
#if TH_MODE == TH_SLOT
    #define PUSHING 1
#else
    #define PUSHING 0
#endif

using namespace th;

namespace {
std::uintptr_t         g_top = 0, g_low = 0;
int                    g_laps = 0;
[[gnu::noinline]] void touch() noexcept {
    char c;
    auto a = reinterpret_cast<std::uintptr_t>(&c);
    if (a < g_low) {
        g_low = a;
    }
}
#if MISTAKE == 64
std::mutex g_lock;
void       hung() noexcept {
    std::puts("HANGS");
    std::exit(0);
}
#endif
} // namespace

// Completes inline.
struct leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R    rcvr;
        auto start(TH_DRIVER) & noexcept {
            touch();
            ++g_laps;
            return later<set_value_t()>(rcvr TH_AND_PASS);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

// What every algorithm below shares: one child, completing with
// set_value_t(), and a receiver.
template <class Derived, class R>
struct base_rcvr : operation_handle<base_rcvr<Derived, R>, Derived> {
    using base_t = operation_handle<base_rcvr, Derived>;
    using base_t::base_t;

  private:
    friend base_t;
    template <class Sig>
    static void* destination_for(Derived&) noexcept {
        return nullptr;
    }
    static env_of_t<R> env_for(Derived& self) noexcept { return th::get_env(self.rcvr); }
    template <class Sig>
    static auto resume(Derived& self TH_AND_DRIVER) noexcept {
        return self.done(TH_PASS);
    }
};
template <template <class, class> class Op, class Child>
struct algorithm {
    Child child;
    int   n = 0;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    Op<Child, R> connect(R r) && noexcept {
        return Op<Child, R>(std::move(child), n, std::move(r));
    }
};

// ---- a loop of n laps ---------------------------------------------------------
template <class Child, class R>
struct loop_op {
    using child_t = connect_result_t<Child, base_rcvr<loop_op, R>>;
    Child         child;
    int           left;
    R             rcvr;
    slot<child_t> op;
    loop_op(Child c, int n, R r) noexcept : child(c), left(n), rcvr(std::move(r)) {}

    child_t& fresh() noexcept {
        return op.emplace_from(
            [&] { return th::connect(Child(child), base_rcvr<loop_op, R>{this}); });
    }
#if PUSHING
    #if MISTAKE == 0
    passed_on laps(child_t& c, auto d) noexcept {
        for (;;) {
            void*     asked  = nullptr;
            passed_on passed = c.start(d.template within<loop_op>(asked));
            if (asked == nullptr) {
                return passed;
            }
        }
    }
    #endif
    passed_on start(auto d) & noexcept {
    #if MISTAKE == 0
        return laps(fresh(), d);
    #elif MISTAKE == 51
        th::run_start(fresh());
        return no_operation{};
    #else
        return fresh().start(d);
    #endif
    }
    template <class D>
    passed_on done(D d) noexcept {
        op.reset();
        if (--left == 0) {
            return later<set_value_t()>(rcvr, d);
        }
        child_t& c = fresh();
    #if MISTAKE == 0
        if constexpr (D::template inside<loop_op>) {
            return d.template ask<loop_op>(&c);
        } else {
            return laps(c, d);
        }
    #elif MISTAKE == 51
        th::run_start(c);
        return no_operation{};
    #else
        return c.start(d); // as C++26 would
    #endif
    }
#else
    erased_handle start() & noexcept {
    #if MISTAKE == 51
        th::run_start(fresh());
        return {};
    #else
        return th::start(fresh());
    #endif
    }
    erased_handle done() noexcept {
        op.reset();
        if (--left == 0) {
            return later<set_value_t()>(rcvr);
        }
        child_t& c = fresh();
    #if MISTAKE == 0
        return start_later(c);
    #elif MISTAKE == 51
        th::run_start(c);
        return {};
    #elif MISTAKE == 12
        return settle(th::start(c));
    #else
        return th::start(c); // as C++26 would
    #endif
    }
#endif
};

// ---- a step in the middle: passes its child's completion on ----------------------
template <class Child, class R>
struct middle_op {
    R                                                rcvr;
    int                                              n;
    int                                              mine = 0;
    connect_result_t<Child, base_rcvr<middle_op, R>> op;
    middle_op(Child c, int n_, R r) noexcept
        : rcvr(std::move(r)),
          n(n_),
          op(th::connect(std::move(c), base_rcvr<middle_op, R>{this})) {}
#if PUSHING
    #if MISTAKE == 71
    passed_on start() & noexcept { return op.start(); }
    #elif MISTAKE == 72
    passed_on start(driver_ref<> d) & noexcept { return op.start(d); }
    #elif MISTAKE == 73
    passed_on start(auto d) & noexcept { return op.start(driver_ref<>(d.erased())); }
    #else
    passed_on start(auto d) & noexcept { return op.start(d); }
    #endif
    passed_on done(auto d) noexcept {
    #if MISTAKE == 21
        if (n == 0) {
            return later<set_value_t()>(rcvr, d);
        }
    #elif MISTAKE == 22
        (void)n;
        rcvr.template complete<set_value_t()>();
        return no_operation{};
    #elif MISTAKE == 23
        if (n == 0) {
            return later<set_value_t()>(rcvr, d);
        }
        return no_operation{};
    #elif MISTAKE == 24
        auto passed = later<set_value_t()>(rcvr, d);
        return no_operation{};
    #elif MISTAKE == 31 || MISTAKE == 32
        later<set_value_t()>(rcvr, d);
        return later<set_value_t()>(rcvr, d);
    #elif MISTAKE == 61
        passed_on passed = later<set_value_t()>(rcvr, d);
        ++mine;
        return passed;
    #elif MISTAKE == 64
        std::unique_lock lock(g_lock, std::try_to_lock);
        if (!lock) {
            hung();
        }
        return later<set_value_t()>(rcvr, d);
    #else
        return later<set_value_t()>(rcvr, d);
    #endif
    }
#else
    auto start() & noexcept { return th::start(op); }
    #if MISTAKE == 74
    static erased_handle thunk(void* self, deferrer&) noexcept {
        return settle(
            static_cast<middle_op*>(self)->rcvr.template complete<set_value_t()>());
    }
    erased_handle done() noexcept { return {&thunk, this}; }
    #else
    erased_handle done() noexcept {
        #if MISTAKE == 21
        if (n == 0) {
            return later<set_value_t()>(rcvr);
        }
        #elif MISTAKE == 22
        later<set_value_t()>(rcvr);
        return {};
        #elif MISTAKE == 23
        if (n == 0) {
            return later<set_value_t()>(rcvr);
        }
        return {};
        #elif MISTAKE == 24
        auto h = later<set_value_t()>(rcvr);
        return {};
        #elif MISTAKE == 31 || MISTAKE == 32
        later<set_value_t()>(rcvr);
        return later<set_value_t()>(rcvr);
        #elif MISTAKE == 61
        auto h = later<set_value_t()>(rcvr);
        ++mine;
        return h;
        #elif MISTAKE == 64
        std::unique_lock lock(g_lock, std::try_to_lock);
        if (!lock) {
            hung();
        }
        return later<set_value_t()>(rcvr);
        #else
        return later<set_value_t()>(rcvr);
        #endif
    }
    #endif
#endif
};

// ---- owns its child's operation on the heap, and frees it when it completes ------
template <class Child, class R>
struct freeing_op {
    using child_t = connect_result_t<Child, base_rcvr<freeing_op, R>>;
    R                        rcvr;
    std::unique_ptr<child_t> op;
    freeing_op(Child c, int, R r) noexcept
        : rcvr(std::move(r)),
          op(new child_t(th::connect(std::move(c), base_rcvr<freeing_op, R>{this}))) {}
    auto start(TH_DRIVER) & noexcept { return th::start(*op TH_AND_PASS); }
    auto done(TH_DRIVER) noexcept {
        op.reset();
        return later<set_value_t()>(rcvr TH_AND_PASS);
    }
};

// ---- starts a child that lives on the machine stack ------------------------------
template <class Child, class R>
struct local_op {
    Child child;
    R     rcvr;
    local_op(Child c, int, R r) noexcept : child(c), rcvr(std::move(r)) {}
    auto start(TH_DRIVER) & noexcept {
        auto op = th::connect(Child(child), base_rcvr<local_op, R>{this});
        return th::start(op TH_AND_PASS);
    }
    auto done(TH_DRIVER) noexcept { return later<set_value_t()>(rcvr TH_AND_PASS); }
};

// ---- starts two children, and completes when both have -----------------------------
template <class Child, class R>
struct both_op {
    using first_t = boundary_sender<Child>;
#if MISTAKE == 42
    using second_t = Child;
#else
    using second_t = boundary_sender<Child>;
#endif
    R                                                 rcvr;
    int                                               left = 2;
    connect_result_t<first_t, base_rcvr<both_op, R>>  a;
    connect_result_t<second_t, base_rcvr<both_op, R>> b;
    both_op(Child c, int, R r) noexcept
        : rcvr(std::move(r)),
          a(th::connect(first_t{c}, base_rcvr<both_op, R>{this})),
          b(th::connect(second_t{c}, base_rcvr<both_op, R>{this})) {}
#if PUSHING
    #if MISTAKE == 43
    passed_on start(auto d) & noexcept {
        passed_on passed = a.start(d);
        passed           = b.start(d);
        return passed;
    }
    #else
    passed_on start(auto d) & noexcept {
        a.start(d);
        return b.start(d);
    }
    #endif
    passed_on done(auto d) noexcept {
        if (--left == 0) {
            return later<set_value_t()>(rcvr, d);
        }
        return no_operation{};
    }
#else
    #if MISTAKE == 43
    erased_handle start() & noexcept {
        erased_handle h = th::start(a);
        h               = th::start(b);
        return h;
    }
    #else
    erased_handle start() & noexcept {
        th::start(a);
        return th::start(b);
    }
    #endif
    erased_handle done() noexcept {
        if (--left == 0) {
            return later<set_value_t()>(rcvr);
        }
        return {};
    }
#endif
};

// ---- holds a gate round its child ---------------------------------------------------
template <class Child, class R>
struct holding_op {
    R                                                 rcvr;
    serial_gate*                                      gate;
    connect_result_t<Child, base_rcvr<holding_op, R>> op;
    serial_gate::waiter                               waiting;
#if !PUSHING
    serial_gate::waiter* admitted = nullptr;
#endif
    inline static serial_gate the_gate;
    holding_op(Child c, int, R r) noexcept
        : rcvr(std::move(r)),
          gate(&the_gate),
          op(th::connect(std::move(c), base_rcvr<holding_op, R>{this})) {}
#if PUSHING
    passed_on start(auto d) & noexcept {
        waiting.then = operation_handle<decltype(op)>(&op);
        if (gate->acquire(waiting)) {
            return op.start(d);
        }
        return no_operation{};
    }
    passed_on done(auto d) noexcept {
        serial_gate::waiter* w = gate->release();
        if (w == nullptr) {
            return later<set_value_t()>(rcvr, d);
        }
    #if MISTAKE == 13
        (void)w->then(d.erased());
        return later<set_value_t()>(rcvr, d);
    #else
        waiting.then = erased_handle(rcvr.template complete<set_value_t()>());
        d.push_front(*w);
        d.push_back(waiting);
        return no_operation{};
    #endif
    }
#else
    erased_handle start() & noexcept {
        waiting.then = operation_handle<decltype(op)>(&op);
        if (gate->acquire(waiting)) {
            return th::start(op);
        }
        return {};
    }
    erased_handle defer(deferrer& d) noexcept {
    #if MISTAKE == 13
        erased_handle left = admitted->then(d);
        if (left) {
            waiting.then = left;
            d.push_back(waiting);
        }
        return later<set_value_t()>(rcvr);
    #else
        waiting.then = later<set_value_t()>(rcvr);
        d.push_front(*admitted);
        d.push_back(waiting);
        return {};
    #endif
    }
    auto done() noexcept {
        admitted = gate->release();
        return either(
            admitted == nullptr,
            [&] { return later<set_value_t()>(rcvr); },
            [&] { return deferring_handle<holding_op>(this); });
    }
#endif
};

// Completes when its handle is run.
struct manual {
    erased_handle* at;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R              rcvr;
        erased_handle* at;
        no_operation   start(TH_DRIVER) & noexcept {
            *at = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), at};
    }
};

// A root that counts how often it's completed.
struct root_count {
    int done = 0;
};
struct counting_rcvr : operation_handle<counting_rcvr, root_count> {
    using base_t = operation_handle<counting_rcvr, root_count>;
    using base_t::base_t;

  private:
    friend base_t;
    template <class Sig>
    static void* destination_for(root_count&) noexcept {
        return nullptr;
    }
    static auto env_for(root_count&) noexcept { return root_env_t<never_stop_token>{}; }
    template <class Sig>
    static no_operation resume(root_count& self TH_AND_DRIVER) noexcept {
        ++self.done;
        return {};
    }
};

[[gnu::noinline]] static int
report(int completed, int expected, int laps, int expected_laps) {
    const char* what = completed < expected || laps < expected_laps ? "LOST"
                       : completed > expected                       ? "TWICE"
                                                                    : "ok";
    std::printf("%s depth=%ld\n", what, long(g_top - g_low));
    return 0;
}

template <class S>
[[gnu::noinline]] static int run_one(S s, int laps) {
    root_count st;
    auto       op = th::connect(std::move(s), counting_rcvr{&st});
    th::run_start(op);
    return report(st.done, 1, g_laps, laps);
}

#if MISTAKE == 0 || MISTAKE == 13 || MISTAKE == 74
template <class C>
static int run_gate(int n, C c) {
    using S = algorithm<holding_op, C>;
    using O = connect_result_t<S, counting_rcvr>;
    erased_handle finish;
    root_count    st;
    auto          holder =
        th::connect(algorithm<holding_op, manual>{{&finish}}, counting_rcvr{&st});
    // the holder shares the waiters' gate
    holder.gate = &O::the_gate;
    th::run_start(holder);
    std::vector<std::unique_ptr<O>> ws;
    for (int i = 0; i < n; ++i) {
        ws.emplace_back(new O(th::connect(S{c}, counting_rcvr{&st})));
        th::run_start(*ws.back());
    }
    th::run(finish);
    return report(st.done, n + 1, g_laps, n);
}
#endif

int main(int argc, char** argv) {
    [[maybe_unused]] int n = argc > 1 ? std::atoi(argv[1]) : 1;
    char                 c;
    g_top = g_low = reinterpret_cast<std::uintptr_t>(&c);
#if MISTAKE == 0
    if (argc > 2) {
        return run_gate(n, leaf{});
    }
#endif
#if MISTAKE == 0 || MISTAKE == 11 || MISTAKE == 12 || MISTAKE == 51
    return run_one(algorithm<loop_op, leaf>{{}, n}, n);
#elif MISTAKE == 13
    return run_gate(n, leaf{});
#elif MISTAKE == 74
    return run_gate(n, algorithm<middle_op, leaf>{});
#elif MISTAKE == 63
    return run_one(algorithm<local_op, algorithm<middle_op, leaf>>{{{}, 1}, 1}, 1);
#elif MISTAKE == 64
    return run_one(algorithm<middle_op, algorithm<middle_op, leaf>>{{{}, 1}, 1}, 1);
#elif (MISTAKE >= 21 && MISTAKE <= 24) || MISTAKE == 31
    return run_one(algorithm<middle_op, leaf>{{}, 1}, 1);
#elif MISTAKE == 32
    return run_one(erase_boundary(algorithm<middle_op, leaf>{{}, 1}), 1);
#elif MISTAKE >= 41 && MISTAKE <= 43
    return run_one(algorithm<both_op, leaf>{}, 2);
#elif MISTAKE == 61
    return run_one(algorithm<freeing_op, algorithm<middle_op, leaf>>{}, 1);
#else // 71 to 73: the step is inside a library loop
    int k = 0;
    return run_one(repeat_until(then(algorithm<middle_op, leaf>{},
                                     [&]() noexcept { return ++k == n; })),
                   n);
#endif
}
