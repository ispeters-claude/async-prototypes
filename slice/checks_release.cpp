// C++26's two ways of bounding a gate cascade's stack, against DEFER's: a
// serial_gate whose contended release (TH_GATE_RELEASE, see gate.hpp) is
//   0: DEFER's seq_deferred, or a nested driver in the other modes;
//   1: a hop through a scheduler (a task queue, drained here);
//   2: a thread-local trampoline;
//   3: an ambient store with the deferrer's verbs (W front, R back);
//   4: competitive succession: the heir re-contends later, R runs now.
// Also barging: the holder's parent, as it completes, starts another
// operation on the gate. Which gets the gate first, it or the waiter the
// holder released to? Succession lets the barger in and requeues the heir at
// the front; the others hand the gate over, so the barger queues.
//
// For n waiters queued behind a holder, it reports the machine stack's depth
// and whether every waiter's child started before the previous holder's
// parent completed (W before R), and checks that everything ran once.
//
// With TH_COUNT_LIST (DEFER), also the deferral list's high-water mark, and
// R's wait: the steps the drivers ran between a holder's release (its
// child's start, which completes inline) and its parent's completion.
// TH_GATE_W_BACK puts W at the back instead of the front.
//
//   checks_release N...
#include "gate.hpp"
#if TH_GATE_RELEASE != 1
    #include "sched.hpp"
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

std::uintptr_t   g_top = 0, g_low = ~std::uintptr_t(0);
std::vector<int> g_trace; // +id: a protected child started; -id: its parent completed
#ifdef TH_COUNT_LIST
std::vector<long> g_step; // the step count at each g_trace entry
void note(int id) {
    g_trace.push_back(id);
    g_step.push_back(th::list_count::steps);
}
#else
void note(int id) { g_trace.push_back(id); }
#endif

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
            note(id);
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

static bool check_cascade(int n) {
    serial_gate   g;
    task_queue    q;
    erased_handle finish;
#if TH_GATE_RELEASE == 1
    g.hop = &q;
#endif
    g_trace.clear();
#ifdef TH_COUNT_LIST
    g_step.clear();
    th::list_count::reset();
#endif
    mark_top();

    auto parent = [](int i) { return [i] { note(-i); }; };
    using waiter_t = task<decltype(then(locked(g, leaf{1}), parent(1)))>;

    task holder(then(locked(g, manual{&finish}), [] { note(0); }));
    holder.start();
    std::vector<std::unique_ptr<waiter_t>> ws;
    for (int i = 1; i <= n; ++i) {
        ws.push_back(std::make_unique<waiter_t>(then(locked(g, leaf{i}), parent(i))));
        ws.back()->start(); // queued
    }
    th::run(finish);
    q.poll(&q);

    std::vector<long> w(n + 1, -1), r(n + 1, -1);
    for (long i = 0; i < long(g_trace.size()); ++i) {
        if (g_trace[i] > 0) {
            w[g_trace[i]] = i;
        } else if (g_trace[i] < 0) {
            r[-g_trace[i]] = i;
        }
    }
    bool ok = holder.done() && g.idle() && long(g_trace.size()) == 2L * n + 1;
    bool w_before_r = true;
    for (int i = 1; i <= n; ++i) {
        ok = ok && ws[i - 1]->done() && w[i] >= 0 && r[i] > w[i];
        if (i < n) {
            w_before_r = w_before_r && w[i + 1] < r[i];
        }
    }
    std::printf("release %d: %7d waiters, stack %8ld B, W before R: %-3s %s\n", TH_GATE_RELEASE,
                n, depth(), w_before_r ? "yes" : "no", ok ? "ok" : "FAIL");
#ifdef TH_COUNT_LIST
    // R's wait, for each waiter whose release (to the next) came after its
    // child's start: from +i to -i.
    long most = 0, total = 0;
    for (int i = 1; i <= n; ++i) {
        long wait = g_step[r[i]] - g_step[w[i]];
        most      = wait > most ? wait : most;
        total += wait;
    }
    std::printf("    list high water %ld nodes; R's wait: mean %.1f, max %ld steps\n",
                th::list_count::high_water, double(total) / n, most);
#endif
    return ok;
}

static bool check_barging() {
    serial_gate   g;
    task_queue    q;
    erased_handle finish;
#if TH_GATE_RELEASE == 1
    g.hop = &q;
#endif
    g_trace.clear();
    auto barging = then(locked(g, leaf{2}), [] { note(-2); });
    task barger(std::move(barging));
    task     holder(then(locked(g, manual{&finish}), [&barger] {
        note(0);
        barger.start(); // barges in as the holder completes
    }));
    task waiter(then(locked(g, leaf{1}), [] { note(-1); }));
    holder.start();
    waiter.start(); // queued
    th::run(finish);
    q.poll(&q);
    bool ok = holder.done() && waiter.done() && barger.done() && g.idle() &&
              g_trace.size() == 5;
    long w = -1, b = -1;
    for (long i = 0; i < long(g_trace.size()); ++i) {
        w = g_trace[i] == 1 ? i : w;
        b = g_trace[i] == 2 ? i : b;
    }
    std::printf("release %d: barging: %s first: %s\n", TH_GATE_RELEASE,
                b < w ? "the barger" : "the waiter", ok ? "ok" : "FAIL");
    return ok;
}

int main(int argc, char** argv) {
    bool ok = check_barging();
    for (int i = 1; i < argc; ++i) {
        ok = check_cascade(std::atoi(argv[i])) && ok;
    }
    return ok ? 0 : 1;
}
