// The reader-writer gate's checks (stage 6): results, order and machine-stack
// depth by N, and the red team's rt5 case across threads.
//
//   burst:    a writer releases to N queued readers. Every reader's critical
//             section runs once, and (DEFER) every reader starts before any
//             reader's continuation runs, on the releasing driver.
//   cascade:  N groups of a writer and two readers, queued behind a writer:
//             critical sections run in queue order; the stack doesn't grow
//             with N in DEFER, and grows in the nested modes.
//   sharing:  a reader joins a reader that holds the gate; a reader queues
//             behind a waiting writer.
//   rt5:      reader 1's critical section moves to a pool worker and finishes
//             there while the main thread is still starting readers 2 and 3.
//             Reader 2's critical section waits until reader 1's continuation
//             has run: with nothing parked on the releasing driver it runs on
//             the worker at once; parked, reader 2 would wait for ever (here,
//             a timeout). Writers and readers check exclusion throughout.
//
// `checks_rw N` caps N (the nested baselines overflow the stack long before
// 1,000,000). Run under ThreadSanitizer as well.
#include "rw_gate.hpp"
#include "sched.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

namespace {

std::uintptr_t   g_top = 0, g_low = ~std::uintptr_t(0);
std::vector<int> g_trace; // +id: a critical section started; -id: its parent continued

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

bool expect(const char* what, bool ok) {
    std::printf("%-62s %s\n", what, ok ? "ok" : "FAIL");
    return ok;
}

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

// A root that outlives its start, on one thread.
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

static auto parent(int i) {
    return [i] { g_trace.push_back(-i); };
}

// Where each id's critical section started (w) and its parent continued (r).
struct positions {
    std::vector<long> w, r;
    explicit positions(int n) : w(n + 2, -1), r(n + 2, -1) {
        for (long i = 0; i < long(g_trace.size()); ++i) {
            (g_trace[i] > 0 ? w : r)[std::abs(g_trace[i])] = i;
        }
    }
};

static bool check_burst(int n) {
    rw_gate       g;
    erased_handle finish;
    g_trace.clear();
    mark_top();

    using reader_t = task<decltype(then(read_locked(g, leaf{1}), parent(1)))>;
    task holder(then(write_locked(g, manual{&finish}), [] {}));
    holder.start();
    std::vector<std::unique_ptr<reader_t>> rs;
    for (int i = 1; i <= n; ++i) {
        rs.push_back(std::make_unique<reader_t>(then(read_locked(g, leaf{i}), parent(i))));
        rs.back()->start(); // queued behind the writer
    }
    bool queued = g_trace.empty();
    th::run(finish); // the writer releases to every reader

    positions p(n);
    bool      ok = queued && holder.done() && g.idle() && long(g_trace.size()) == 2L * n;
    long      last_start = -1, first_cont = long(g_trace.size());
    for (int i = 1; i <= n; ++i) {
        ok = ok && rs[i - 1]->done() && p.w[i] >= 0 && p.r[i] > p.w[i];
        ok = ok && (i == 1 || p.w[i] > p.w[i - 1]); // started in queue order
        last_start = std::max(last_start, p.w[i]);
        first_cont = std::min(first_cont, p.r[i]);
    }
    bool all_first = last_start < first_cont;
    if (!ok && n <= 3) {
        std::printf("  queued %d holder %d idle %d size %zu:", queued, holder.done(), g.idle(), g_trace.size());
        for (int x : g_trace) {
            std::printf(" %d", x);
        }
        std::printf("\n");
    }
#if TH_HAS_DEFERRER
    ok = ok && all_first;
#endif
    char line[128];
    std::snprintf(line,
                  sizeof line,
                  "burst: %7d readers, stack %7ld B, all start first: %s",
                  n,
                  depth(),
                  all_first ? "yes" : "no");
    return expect(line, ok);
}

// N groups (writer, reader, reader) queued behind a writer. Ids: group k's
// writer 3k+1, readers 3k+2 and 3k+3.
static bool check_cascade(int n) {
    rw_gate       g;
    erased_handle finish;
    g_trace.clear();
    mark_top();

    using writer_t = task<decltype(then(write_locked(g, leaf{1}), parent(1)))>;
    using reader_t = task<decltype(then(read_locked(g, leaf{1}), parent(1)))>;
    task holder(then(write_locked(g, manual{&finish}), [] {}));
    holder.start();
    std::vector<std::unique_ptr<writer_t>> ws;
    std::vector<std::unique_ptr<reader_t>> rs;
    for (int k = 0; k < n; ++k) {
        ws.push_back(std::make_unique<writer_t>(then(write_locked(g, leaf{3 * k + 1}),
                                                     parent(3 * k + 1))));
        ws.back()->start();
        for (int j = 2; j <= 3; ++j) {
            rs.push_back(std::make_unique<reader_t>(then(read_locked(g, leaf{3 * k + j}),
                                                         parent(3 * k + j))));
            rs.back()->start();
        }
    }
    bool queued = g_trace.empty();
    th::run(finish);

    // Critical sections in queue order; every one, and every continuation,
    // once; in DEFER, each group's readers both start before either's
    // continuation.
    std::vector<int> starts;
    for (int x : g_trace) {
        if (x > 0) {
            starts.push_back(x);
        }
    }
    bool ok = queued && holder.done() && g.idle() && long(g_trace.size()) == 6L * n &&
              long(starts.size()) == 3L * n;
    for (int i = 0; ok && i < 3 * n; ++i) {
        ok = starts[i] == i + 1;
    }
    positions p(3 * n);
    bool      paired = true;
    for (int k = 0; k < n; ++k) {
        int a = 3 * k + 2, b = 3 * k + 3;
        ok     = ok && p.r[a] > p.w[a] && p.r[b] > p.w[b] && p.r[3 * k + 1] > p.w[3 * k + 1];
        paired = paired && std::max(p.w[a], p.w[b]) < std::min(p.r[a], p.r[b]);
    }
    for (auto& w : ws) {
        ok = ok && w->done();
    }
    for (auto& r : rs) {
        ok = ok && r->done();
    }
#if TH_HAS_DEFERRER
    ok = ok && paired;
#endif
    if (!ok && n <= 3) {
        std::printf("  queued %d holder %d idle %d size %zu:", queued, holder.done(), g.idle(), g_trace.size());
        for (int x : g_trace) {
            std::printf(" %d", x);
        }
        std::printf("\n");
    }
    char line[128];
    std::snprintf(line,
                  sizeof line,
                  "cascade: %7d groups, stack %7ld B, readers paired: %s",
                  n,
                  depth(),
                  paired ? "yes" : "no");
    return expect(line, ok);
}

// A reader joins a reader that holds the gate (it runs at once); a writer
// queues behind them, and a later reader queues behind the writer.
static bool check_sharing() {
    rw_gate       g;
    erased_handle finish;
    g_trace.clear();
    task a(then(read_locked(g, manual{&finish}), parent(1)));
    a.start();
    task b(then(read_locked(g, leaf{2}), parent(2)));
    b.start(); // shares the gate with a
    task w(then(write_locked(g, leaf{3}), parent(3)));
    w.start(); // queued behind a
    task c(then(read_locked(g, leaf{4}), parent(4)));
    c.start(); // queued behind w, though readers hold the gate
    bool before = g_trace == std::vector<int>{2, -2};
    th::run(finish);
    // a's release is the last reader's: to w, whose release admits c. In
    // DEFER a's parent and w's are deferred, in that order; nested, w and c
    // run inside a's release, before a's parent.
#if TH_HAS_DEFERRER
    std::vector<int> want{2, -2, 3, 4, -4, -1, -3};
#else
    std::vector<int> want{2, -2, 3, 4, -4, -3, -1};
#endif
    bool ok = before && a.done() && b.done() && w.done() && c.done() && g.idle() && g_trace == want;
    if (!ok) {
        for (int x : g_trace) {
            std::printf(" %d", x);
        }
        std::printf("\n");
    }
    return expect("sharing: readers share, a reader queues behind a writer", ok);
}

// ---- rt5, across threads ----------------------------------------------------
namespace {

class latch {
  public:
    explicit latch(int n) noexcept : n_(n) {}
    void arrive() noexcept { n_.fetch_sub(1, std::memory_order_acq_rel); }
    void wait() noexcept {
        while (n_.load(std::memory_order_acquire) != 0) {
            std::this_thread::yield();
        }
    }

  private:
    std::atomic<int> n_;
};

// A root whose completion, on whatever thread, arrives at a latch as the last
// thing it does.
template <class S>
struct root_task {
    struct state {
        latch* done;
    };
    struct rcvr_t : operation_handle<rcvr_t, state> {
        using base_t = operation_handle<rcvr_t, state>;
        using base_t::base_t;

      private:
        friend base_t;
        template <class Sig>
        static void* destination_for(state&) noexcept {
            static_assert(!has_payload<Sig>, "these roots take no payloads");
            return nullptr;
        }
        template <class Sig>
        TH_INLINE static no_operation resume(state& st TH_AND_DRIVER) noexcept {
            st.done->arrive();
            return {};
        }
    };
    using op_t = connect_result_t<S, rcvr_t>;
    state      st;
    slot<op_t> op;
    root_task(S s, latch& done) : st{&done} {
        op.emplace_from([&] { return th::connect(std::move(s), rcvr_t{&st}); });
    }
    root_task(root_task&&) = delete;
    void start() noexcept { th::run_start(*op); }
};

struct exclusion {
    std::atomic<int>  readers{0}, writers{0};
    std::atomic<bool> broken{false};
    void              read() noexcept {
        readers.fetch_add(1, std::memory_order_acq_rel);
        if (writers.load(std::memory_order_acquire) != 0) {
            broken = true;
        }
    }
    void unread() noexcept { readers.fetch_sub(1, std::memory_order_acq_rel); }
    void write() noexcept {
        if (writers.fetch_add(1, std::memory_order_acq_rel) != 0 ||
            readers.load(std::memory_order_acquire) != 0) {
            broken = true;
        }
    }
    void unwrite() noexcept { writers.fetch_sub(1, std::memory_order_acq_rel); }
};

} // namespace

static bool check_rt5(thread_pool& pool, int rounds) {
    using clock      = std::chrono::steady_clock;
    bool not_parked  = true;
    bool other_thread = true;
    bool excluded    = true;
    for (int round = 0; round < rounds; ++round) {
        rw_gate           g;
        exclusion         ex;
        erased_handle     finish;
        latch             done(5);
        std::atomic<bool> r1_continued{false};
        std::thread::id   r1_where;
        bool              timed_out = false;
        auto              main_id   = std::this_thread::get_id();

        root_task holder(then(write_locked(g, manual{&finish}), [&]() noexcept {}), done);
        holder.start();
        // Reader 1: its critical section ends on a pool worker.
        root_task r1(then(read_locked(g,
                                      then(continues_on(then(just(), [&]() noexcept { ex.read(); }),
                                                        pool.get_scheduler()),
                                           [&]() noexcept { ex.unread(); })),
                          [&]() noexcept {
                              r1_where = std::this_thread::get_id();
                              r1_continued.store(true, std::memory_order_release);
                          }),
                     done);
        r1.start();
        // Reader 2: waits, inside its critical section on the launching
        // thread, for reader 1's continuation.
        root_task r2(then(read_locked(g,
                                      then(just(),
                                           [&]() noexcept {
                                               ex.read();
                                               auto until = clock::now() + std::chrono::seconds(5);
                                               while (!r1_continued.load(std::memory_order_acquire)) {
                                                   if (clock::now() > until) {
                                                       timed_out = true;
                                                       break;
                                                   }
                                                   std::this_thread::yield();
                                               }
                                               ex.unread();
                                           })),
                          [&]() noexcept {}),
                     done);
        r2.start();
        root_task r3(then(read_locked(g,
                                      then(just(),
                                           [&]() noexcept {
                                               ex.read();
                                               ex.unread();
                                           })),
                          [&]() noexcept {}),
                     done);
        r3.start();
        // A writer behind the readers: admitted by the last reader, on
        // whichever thread that is.
        root_task w2(then(write_locked(g,
                                       then(just(),
                                            [&]() noexcept {
                                                ex.write();
                                                ex.unwrite();
                                            })),
                          [&]() noexcept {}),
                     done);
        w2.start();
        th::run(finish); // the holder releases to readers 1, 2 and 3
        done.wait();
        not_parked   = not_parked && !timed_out;
        other_thread = other_thread && r1_where != main_id;
        excluded     = excluded && !ex.broken && g.idle();
    }
    char line[128];
    std::snprintf(line, sizeof line, "rt5 x%d: reader 1 continues on its worker at once", rounds);
    bool ok = expect(line, not_parked && other_thread);
    return expect("rt5: writers exclude readers throughout", excluded) && ok;
}

int main(int argc, char** argv) {
    static const char* modes[] = {"EAGER", "ERASED", "TYPED", "VARIANT", "DEFER", "SLOT"};
#ifdef TH_MUSTTAIL
    std::printf("mode %s, guaranteed tail calls\n", modes[TH_MODE]);
#else
    std::printf("mode %s\n", modes[TH_MODE]);
#endif
    long cap    = argc > 1 ? std::atol(argv[1]) : 1000000;
    int  rounds = argc > 2 ? std::atoi(argv[2]) : 200;
    bool ok     = check_sharing();
    for (long n : {1L, 1000L, 1000000L}) {
        if (n > cap) {
            break;
        }
        ok = check_burst(int(n)) && ok;
        ok = check_cascade(int(n)) && ok;
    }
    {
        thread_pool pool(2);
        ok = check_rt5(pool, rounds) && ok;
    }
    std::printf("rw checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
