// Execution resources and the deferral protocol: a serializing executor over
// a two-worker pool, and affine. Run under ThreadSanitizer as well.
//
//   - the executor runs its tasks one at a time and in order;
//   - work a task defers (a gate's release, here) runs before the executor's
//     next task: each drain has a driver of its own;
//   - affine delivers where the operation started: a child that completes
//     inline by its type comes back unchanged, in every mode; otherwise DEFER
//     skips the hop when the child completes on that resource (inline at run
//     time, or on the executor), and hops when it completes on a pool worker
//     outside the executor; other modes always hop.
//
// Built with SLICE_COUNT and SLICE_RESOURCE_PROBE.
#include "gate.hpp"
#include "sched.hpp"
#if TH_MODE == TH_DEFER
    #include "coro.hpp"
#endif

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using namespace th;

namespace {

// Counts down to zero, then lets wait() return. The last arrival's writes
// happen before wait() returns.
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

// A root whose completion, on whatever thread, arrives at a latch as the
// last thing it does: after that nothing touches the operation, so whoever
// waits on the latch may destroy it.
template <class S>
struct root_task {
    struct state {
        latch* done;
        int    which = -1;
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
        TH_INLINE static no_operation resume(state& st) noexcept {
            st.which = std::same_as<Sig, set_value_t()> ? 0 : 1;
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
    void start() noexcept { th::run(th::start(*op)); }
};

// Completes inline with set_value_t(), noting its name in a trace that only
// code serialized by the executor touches.
std::vector<const char*> g_trace;
struct note {
    const char* what;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R           rcvr;
        const char* what;
        auto        start() & noexcept {
            g_trace.push_back(what);
            return later<set_value_t()>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), what};
    }
};

// Completes inline, but its type doesn't say so: as far as affine can tell
// at compile time, it might complete anywhere.
struct runtime_inline {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R    rcvr;
        auto start() & noexcept { return erased_handle(later<set_value_t()>(rcvr)); }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

bool expect(const char* what, bool ok) {
    std::printf("%-58s %s\n", what, ok ? "ok" : "FAIL");
    return ok;
}

} // namespace

// The executor runs tasks one at a time, in the order they were pushed.
static bool check_serial(serial_executor& ex) {
    constexpr int    n = 1000;
    latch            done(n);
    std::atomic<int> in_flight{0};
    bool             overlapped = false;
    std::vector<int> order;
    order.reserve(n); // so that push_back, in a noexcept body, never allocates
    auto             body = [&](int i) {
        return [&, i]() noexcept {
            overlapped = overlapped || in_flight.fetch_add(1) != 0;
            order.push_back(i); // unsynchronized: the executor serializes it
            in_flight.fetch_sub(1);
        };
    };
    using S = decltype(then(schedule(ex.get_scheduler()), body(0)));
    std::vector<std::unique_ptr<root_task<S>>> ts;
    for (int i = 0; i < n; ++i) {
        ts.push_back(
            std::make_unique<root_task<S>>(then(schedule(ex.get_scheduler()), body(i)), done));
    }
    for (auto& t : ts) {
        t->start();
    }
    done.wait();
    bool in_order = int(order.size()) == n;
    for (int i = 0; in_order && i < n; ++i) {
        in_order = order[i] == i;
    }
    return expect("serial executor: 1000 tasks, one at a time, in order",
                  !overlapped && in_order);
}

// A gate handoff inside an executor task: the release admits the waiter (W)
// and defers the holder's parent (R). R runs before the executor's next
// task (N), because the drain has a driver of its own.
static bool check_fork_in_executor(serial_executor& ex) {
    serial_gate g;
    latch       done(4);
    g_trace.clear();
    auto sch = ex.get_scheduler();
    // Hold the executor until everything is set up, so that the waiter
    // queues on the gate behind the holder.
    std::atomic<bool> go{false};
    root_task         blocker(then(schedule(sch),
                           [&]() noexcept {
                               while (!go.load(std::memory_order_acquire)) {
                                   std::this_thread::yield();
                               }
                           }),
                      done);
    blocker.start();
    // (vector's push_back may throw; this one never reallocates past 4)
    g_trace.reserve(8);
    auto mark = [&](const char* w) { return [w]() noexcept { g_trace.push_back(w); }; };
    // The holder takes the gate now; its protected child is a hop onto the
    // executor, so its release runs there.
    root_task holder(then(locked(g, schedule(sch)), mark("R")), done);
    holder.start();
    root_task waiter(then(locked(g, note{"W"}), mark("W done")), done);
    waiter.start(); // queued on the gate
    root_task next(then(schedule(sch), mark("N")), done);
    next.start(); // queued on the executor, after the holder's hop
    go.store(true, std::memory_order_release);
    done.wait();
    bool ok = g_trace.size() == 4 && !std::strcmp(g_trace[0], "W") &&
              !std::strcmp(g_trace[1], "W done") && !std::strcmp(g_trace[2], "R") &&
              !std::strcmp(g_trace[3], "N");
    if (!ok) {
        for (auto* w : g_trace) {
            std::printf("  %s\n", w);
        }
    }
    return expect("gate handoff in the executor: W, then R, then the next task", ok);
}

// affine: where does the completion run, and how often did it hop?
// The start scheduler is the executor's own, or (erased) a task_scheduler
// made from it, which captured its token.
template <class Sch = serial_executor::scheduler, class Child>
static bool check_affine(const char* what, serial_executor& ex, Child child, long want_hops) {
    latch       done(1);
    const void* where = nullptr;
    long        hops0 = g_affine_hops.load();
    root_task   t(then(starts_on(Sch(ex.get_scheduler()), affine(std::move(child))),
                       [&]() noexcept { where = g_current_resource; }),
                  done);
    t.start();
    done.wait();
    long hops = g_affine_hops.load() - hops0;
#if TH_MODE != TH_DEFER
    if (!requires { std::move(child).affine(); }) {
        want_hops = 1; // no tokens: always hop
    }
#endif
    char line[96];
    std::snprintf(line, sizeof line, "affine%s, %s: on the executor, %ld hop(s)",
                  std::same_as<Sch, task_scheduler> ? " (erased)" : "", what, hops);
    return expect(line, where == &ex && hops == want_hops);
}

#if TH_MODE == TH_DEFER
// A task's awaits are affine ([task.promise]/6): started on the executor, it
// resumes there after each co_await, wherever the sender completed, and
// reports where it is. With inline_scheduler as its start scheduler type
// nothing is wrapped (no hops), and it carries on wherever it happens to be:
// on the worker that completed the sender, or, if that completion beat the
// end of await_suspend, on the executor, without suspending.
struct inline_env {
    using start_scheduler_type = inline_scheduler;
};
template <class E, class S>
task<const void*, E> where_after(S s) {
    co_await std::move(s);
    co_return g_current_resource;
}
template <class E = default_task_environment, class S>
static bool check_task(const char* what, serial_executor& ex, S s, const void* want, long want_hops,
                       const void* or_want = nullptr) {
    latch       done(1);
    const void* where = nullptr;
    long        hops0 = g_affine_hops.load();
    root_task   t(upon_error(then(starts_on(ex.get_scheduler(), where_after<E>(std::move(s))),
                                  [&](const void* w) noexcept { where = w; }),
                             [](std::exception_ptr) noexcept {}),
                  done);
    t.start();
    done.wait();
    long hops = g_affine_hops.load() - hops0;
    char line[112];
    std::snprintf(line, sizeof line, "task%s, %s: %ld hop(s)",
                  std::same_as<E, inline_env> ? " (inline_scheduler)" : "", what, hops);
    return expect(line, (where == want || (or_want != nullptr && where == or_want)) &&
                            hops == want_hops);
}
#endif

int main() {
    static const char* modes[] = {"EAGER", "ERASED", "TYPED", "VARIANT", "DEFER"};
    std::printf("mode %s\n", modes[TH_MODE]);
    thread_pool     pool(2);
    serial_executor ex(pool.get_scheduler());
    bool            ok = true;
    ok                 = check_serial(ex) && ok;
    ok                 = check_fork_in_executor(ex) && ok;
    static_assert(completes_inline_v<decltype(then(just(), []() noexcept {}))>);
    static_assert(!completes_inline_v<runtime_inline>);
    ok = check_affine("child completes inline, by its type", ex, then(just(), []() noexcept {}), 0) && ok;
    ok = check_affine("child completes inline, at run time", ex, runtime_inline{}, 0) && ok;
    ok = check_affine("child completes on the executor", ex, schedule(ex.get_scheduler()), 0) &&
         ok;
    ok = check_affine("child completes on a pool worker", ex, schedule(pool.get_scheduler()), 1) &&
         ok;
    // Para 5: a child with an affine() member comes back as itself; any
    // other is wrapped.
    static_assert(std::same_as<decltype(affine(just(1))), decltype(just(1))>);
    static_assert(!std::same_as<decltype(affine(runtime_inline{})), runtime_inline>);
    ok = check_affine<task_scheduler>("child completes inline, at run time", ex, runtime_inline{}, 0) &&
         ok;
    ok = check_affine<task_scheduler>("child completes on the executor", ex,
                                      schedule(ex.get_scheduler()), 0) &&
         ok;
    ok = check_affine<task_scheduler>("child completes on a pool worker", ex,
                                      schedule(pool.get_scheduler()), 1) &&
         ok;
#if TH_MODE == TH_DEFER
    {
        // The pool's drivers' token is its queue.
        const void* pool_token = pool.get_scheduler().context();
        ok = check_task("awaits a sender done on a pool worker", ex,
                        schedule(pool.get_scheduler()), &ex, 1) &&
             ok;
        ok = check_task("awaits a sender done on the executor", ex, schedule(ex.get_scheduler()),
                        &ex, 0) &&
             ok;
        ok = check_task("awaits a sender done inline, at run time", ex, runtime_inline{}, &ex, 0) &&
             ok;
        ok = check_task<inline_env>("awaits a sender done on a pool worker", ex,
                                    schedule(pool.get_scheduler()), pool_token, 0, &ex) &&
             ok;
    }
#endif
    std::printf("affine checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
