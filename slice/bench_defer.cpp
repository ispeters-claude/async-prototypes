// The deferral protocol's measured scenarios. Callgrind counts only what runs
// inside measured() (--toggle-collect=measured), so a scenario's cost is the
// delivery or release alone, not building and starting its operations:
//
//   rt4          one asynchronous completion delivered through four `then`s,
//                each of which may throw (two outcomes: VARIANT needs a
//                choice), as the clean-room red team's rt4 measured: each
//                `then` calls add1 through a function pointer
//   rt4_typed    the same, with the function in each `then`'s type (a
//                lambda calling add1), as real code usually has it
//   erased4      one asynchronous completion delivered through four erased
//                boundaries, with a typed `then` after each
//   loop_typed   repeat_until over a child that completes inline, 100 laps: a
//                loop of known types, whole
//   loop_erased  the same, with the child behind an erased boundary
//   loop_mixed   the same, with a child that completes inline every other lap
//                and through the driver in between
//   empty0 to empty100, parse0 to parse100
//                a loop of which that percentage of laps complete inline, with
//                nothing else to do, or folding a 32-byte record into a
//                checksum
//   gate_alone   acquire and release a serial_gate nobody waits on: the whole
//                locked operation, uncontended
//   gate_handoff the holder's child completes with one waiter queued: the
//                release admits the waiter, whose child completes inline, and
//                completes the holder's parent; with TH_GATE_RELEASE=1, draining
//                the queue the release hops through is measured too
//
//   rw_read_alone, rw_write_alone
//                acquire and release an rw_gate nobody else holds, as a reader
//                and as a writer: the whole operation, uncontended
//   rw_to_writer a writer's release to one queued writer, whose child
//                completes inline (gate_handoff, on an rw_gate)
//   rw_to_readers1, rw_to_readers4
//                a writer's release to 1 or 4 queued readers, whose children
//                complete inline: the launch, each reader's yield (all but
//                the last), and every completion
//
//   stop_tree    a stop request on a tree of when_alls of stop_leafs,
//                when_all(when_all(L, L), when_all(L, L)): forwarding the
//                request and delivering every completion
//   any_stop     when_any(stop_leaf, a leaf that completes inline), whole:
//                the race a timeout makes, when the work wins
//
//   all3_typed, all3_erased
//                a when_all of three leaves that complete inline, and of
//                three behind an erased boundary: a launch whose children
//                succeed, leaving nothing and leaving work
//
//   bench_defer <scenario> <n>
#include "gate.hpp"
#include "rw_gate.hpp"
#include "stop.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

using namespace th;

namespace {
erased_handle g_pending;
int           g_sink = 0;
} // namespace

// Completes with set_value_t(int) when g_pending is run.
struct async_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int)>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
            construct_payload<set_value_t(int)>(destination_of<R, set_value_t(int)>(rcvr), 1);
            g_pending = erased_handle(rcvr.template complete<set_value_t(int)>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

// Completes inline with set_value_t().
struct inline_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            return later<set_value_t()>(rcvr TH_AND_PASS);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

// Completes with set_value_t() inside its start, or, every other time,
// through the driver, as a cache does that hits or misses. A hit is a typed
// completion and a miss an erased one, so it can't say that it always
// completes later.
struct mixed_leaf {
    int* count;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R              rcvr;
        int*           count;
#if TH_PUSH
        deferral node{};
#endif
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            return either(
                (++*count & 1) != 0,
                [&] TH_BRANCH { return later<set_value_t()>(rcvr TH_AND_PASS); },
                [&] {
                    erased_handle h = rcvr.template complete<set_value_t()>();
#if TH_MODE == TH_SLOT
    #if TH_PUSH
                    return th_deferrer_.set_next(h, node);
    #else
                    return th_deferrer_.set_next(h);
    #endif
#else
                    return h;
#endif
                });
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), count};
    }
};

// As mixed_leaf, but hits where the caller's pattern says so, one entry a lap.
struct pattern_leaf {
    const unsigned char** at;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R                     rcvr;
        const unsigned char** at;
#if TH_PUSH
        deferral node{};
#endif
        TH_INLINE auto        start(TH_DRIVER) & noexcept {
            return either(
                *(*at)++ != 0,
                [&] TH_BRANCH { return later<set_value_t()>(rcvr TH_AND_PASS); },
                [&] TH_BRANCH {
                    erased_handle h = rcvr.template complete<set_value_t()>();
#if TH_MODE == TH_SLOT
    #if TH_PUSH
                    return th_deferrer_.set_next(h, node);
    #else
                    return th_deferrer_.set_next(h);
    #endif
#else
                    return h;
#endif
                });
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), at};
    }
};

// Completes with set_value_t() when g_pending is run.
struct manual_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
            g_pending = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

template <class S, class Token = never_stop_token>
struct task {
    using sigs = completions_of_t<S, root_env_t<Token>>;
    using op_t = connect_result_t<S, root_rcvr<sigs, Token>>;
    root_state<sigs, Token> st;
    slot<op_t>              op;
    explicit task(S s, Token token = {}) {
        st.token = token;
        op.emplace_from([&] { return th::connect(std::move(s), root_rcvr<sigs, Token>{&st}); });
    }
    task(task&&) = delete;
    TH_INLINE void start() noexcept { th::run_start(*op); }
};

// Everything counted happens in here.
template <class F>
[[gnu::noinline]] void measured(F& f) {
    f();
}

static constexpr int laps = 100; // of the loops

static int add1(int x) { // may throw, as far as `then` knows
    return x + 1;
}

#if TH_MODE != TH_EAGER // EAGER can't build them
// n runs of a loop of `laps` laps, of which share% complete inline, spread
// evenly. body() is what a lap does.
template <class Body>
static void share_loop(long n, int share, Body body) {
    unsigned char inline_lap[laps];
    for (int i = 0; i < laps; ++i) {
        inline_lap[i] = i * 37 % 100 < share; // 37 and 100 share no factor
    }
    for (long i = 0; i < n; ++i) {
        const unsigned char* at = inline_lap;
        int                  k  = 0;
        task                 t(repeat_until(then(pattern_leaf{&at}, [&]() noexcept {
            body(k);
            return ++k == laps;
        })));
        auto                 f = [&] { t.start(); };
        measured(f);
        g_sink += t.st.which;
    }
}
#endif

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(
            stderr,
            "usage: bench_defer "
            "rt4|rt4_typed|erased4|loop_typed|loop_erased|loop_mixed|emptyP|parseP|gate_"
            "alone|gate_"
            "handoff|rw_read_alone|"
            "rw_write_alone|rw_to_writer|rw_to_readers1|rw_to_readers4|stop_tree|"
            "any_stop|all3_typed|all3_erased <n>\n");
        return 2;
    }
    const char* s = argv[1];
    long        n = std::atol(argv[2]);
    if (!std::strcmp(s, "rt4")) {
        for (long i = 0; i < n; ++i) {
            task t(then(then(then(then(async_leaf{}, add1), add1), add1), add1));
            t.start();
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += t.st.template get<set_value_t(int)>();
        }
    } else if (!std::strcmp(s, "rt4_typed")) {
        auto f1 = [](int x) { return add1(x); };
        for (long i = 0; i < n; ++i) {
            task t(then(then(then(then(async_leaf{}, f1), f1), f1), f1));
            t.start();
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += t.st.template get<set_value_t(int)>();
        }
#if TH_MODE != TH_EAGER // EAGER can't build them
    } else if (!std::strcmp(s, "loop_typed")) {
        for (long i = 0; i < n; ++i) {
            int  k = 0;
            task t(repeat_until(
                then(inline_leaf{}, [&]() noexcept { return ++k == laps; })));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strncmp(s, "empty", 5)) {
        share_loop(n, std::atoi(s + 5), [](int) {});
    } else if (!std::strncmp(s, "parse", 5)) {
        // A buffered reader: each lap folds a 32-byte record into a checksum.
        static unsigned char buffer[laps * 32];
        for (int i = 0; i < int(sizeof buffer); ++i) {
            buffer[i] = static_cast<unsigned char>(i * 31);
        }
        unsigned sum = 0;
        share_loop(n, std::atoi(s + 5), [&](int k) {
            unsigned h = 2166136261u; // FNV-1a
            for (const unsigned char* b = buffer + k * 32; b != buffer + k * 32 + 32;
                 ++b) {
                h = (h ^ *b) * 16777619u;
            }
            sum += h;
        });
        g_sink += int(sum);
    } else if (!std::strcmp(s, "loop_mixed")) {
        for (long i = 0; i < n; ++i) {
            int  k = 0, c = 0;
            task t(repeat_until(
                then(mixed_leaf{&c}, [&]() noexcept { return ++k == laps; })));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "loop_erased")) {
        for (long i = 0; i < n; ++i) {
            int  k = 0;
            task t(repeat_until(erase_boundary(
                then(inline_leaf{}, [&]() noexcept { return ++k == laps; }))));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
#endif
    } else if (!std::strcmp(s, "erased4")) {
        auto f1 = [](int x) noexcept { return x + 1; };
        for (long i = 0; i < n; ++i) {
            task t(
                then(erase_boundary(then(
                         erase_boundary(then(
                             erase_boundary(then(erase_boundary(async_leaf{}), f1)), f1)),
                         f1)),
                     f1));
            t.start();
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += t.st.template get<set_value_t(int)>();
        }
    } else if (!std::strcmp(s, "rw_read_alone") || !std::strcmp(s, "rw_write_alone")) {
        rw_gate g;
        if (s[3] == 'r') {
            for (long i = 0; i < n; ++i) {
                task t(read_locked(g, inline_leaf{}));
                auto f = [&] { t.start(); };
                measured(f);
                g_sink += t.st.which;
            }
        } else {
            for (long i = 0; i < n; ++i) {
                task t(write_locked(g, inline_leaf{}));
                auto f = [&] { t.start(); };
                measured(f);
                g_sink += t.st.which;
            }
        }
    } else if (!std::strcmp(s, "rw_to_writer")) {
        rw_gate g;
        for (long i = 0; i < n; ++i) {
            task holder(write_locked(g, manual_leaf{}));
            holder.start();
            task waiter(write_locked(g, inline_leaf{}));
            waiter.start(); // queued
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += holder.st.which + waiter.st.which;
        }
    } else if (!std::strcmp(s, "rw_to_readers1") || !std::strcmp(s, "rw_to_readers4")) {
        rw_gate g;
        int     k = s[13] - '0';
        using reader_t = task<decltype(read_locked(g, inline_leaf{}))>;
        for (long i = 0; i < n; ++i) {
            task holder(write_locked(g, manual_leaf{}));
            holder.start();
            alignas(reader_t) unsigned char buf[4][sizeof(reader_t)];
            reader_t*                        rs[4];
            for (int j = 0; j < k; ++j) {
                rs[j] = ::new (buf[j]) reader_t(read_locked(g, inline_leaf{}));
                rs[j]->start(); // queued
            }
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += holder.st.which;
            for (int j = 0; j < k; ++j) {
                g_sink += rs[j]->st.which;
                rs[j]->~reader_t();
            }
        }
    } else if (!std::strcmp(s, "gate_alone")) {
        serial_gate g;
        for (long i = 0; i < n; ++i) {
            task t(locked(g, inline_leaf{}));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "gate_handoff")) {
        serial_gate g;
#if TH_GATE_RELEASE == 1
        task_queue q; // the scheduler the release hops through, drained here
        g.hop = &q;
#endif
        for (long i = 0; i < n; ++i) {
            task holder(locked(g, manual_leaf{}));
            holder.start();
            task waiter(locked(g, inline_leaf{}));
            waiter.start(); // queued
#if TH_GATE_RELEASE == 1
            auto f = [&q] {
                th::run(g_pending);
                q.poll(&q);
            };
#else
            auto f = [] { th::run(g_pending); };
#endif
            measured(f);
            g_sink += holder.st.which + waiter.st.which;
        }
#if TH_MODE != TH_EAGER // EAGER can't build them
    } else if (!std::strcmp(s, "stop_tree")) {
        for (long i = 0; i < n; ++i) {
            inplace_stop_source src;
            task t(when_all(when_all(stop_leaf{}, stop_leaf{}), when_all(stop_leaf{}, stop_leaf{})),
                   src.get_token());
            t.start();
            auto f = [&] { src.request_stop(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "all3_typed")) {
        for (long i = 0; i < n; ++i) {
            task t(when_all(inline_leaf{}, inline_leaf{}, inline_leaf{}));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "all3_erased")) {
        for (long i = 0; i < n; ++i) {
            task t(when_all(erase_boundary(inline_leaf{}),
                            erase_boundary(inline_leaf{}),
                            erase_boundary(inline_leaf{})));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "any_stop")) {
        for (long i = 0; i < n; ++i) {
            task t(when_any(stop_leaf{}, inline_leaf{}));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
#endif
    } else {
        return 2;
    }
    return g_sink == -1;
}
