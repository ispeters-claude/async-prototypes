// Leftovers that aren't the follower's own work. Following an operation's
// start may leave erased work over, which whoever follows keeps in a node of
// its own until the driver runs it. That is sound only if the work belongs to
// the operation the node lives in. A gate's release once broke it: it
// returned the next waiter's admission (W), another operation's work, so a
// release inside something being launched left W in the launcher's node.
//
//   when_all: the first child holds a serial gate and hands it to another
//             operation when it completes; the second completes inline. The
//             root frees its operation as it completes. With W in the
//             launch's node, the node was still queued when R (the first
//             child's completion) finished the when_all and the root freed
//             it: a use after free (seen under ASan), and W ran after R.
//   rw_gate:  a writer releases to two readers. Reader 1's critical section
//             hands a serial gate to another operation; reader 2's holds the
//             reader-writer gate until later. With W in reader 1's own node,
//             reader 1's release (a yield, reader 2 still reading) was built
//             over that node while it was still queued, and the driver looped
//             for ever (here, an alarm fails the check).
//
// Both run in every mode; the nested modes never had leftovers, and must
// give the same results.
#include "gate.hpp"
#include "rw_gate.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <vector>

namespace {

std::vector<int> g_trace; // +id: a critical section started; -id: a parent continued

bool expect(const char* what, bool ok) {
    std::printf("%-58s %s\n", what, ok ? "ok" : "FAIL");
    return ok;
}

long index_of(int id) {
    for (long i = 0; i < long(g_trace.size()); ++i) {
        if (g_trace[i] == id) {
            return i;
        }
    }
    return -1;
}

} // namespace

namespace th {

// Completes inline with set_value_t(), noting its id.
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
            g_trace.push_back(id);
            return later<set_value_t()>(rcvr TH_AND_PASS);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id};
    }
};

// Calls f(p) (here: starts another operation), notes its id, and completes
// inline with set_value_t().
struct poke {
    int id;
    void (*f)(void*);
    void* p;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R     rcvr;
        int   id;
        void  (*f)(void*);
        void* p;
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            g_trace.push_back(id);
            f(p);
            return later<set_value_t()>(rcvr TH_AND_PASS);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id, f, p};
    }
};

// Completes with set_value_t() when the handle it leaves in *slot runs.
struct manual {
    int            id;
    erased_handle* slot;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R              rcvr;
        int            id;
        erased_handle* slot;
        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
            g_trace.push_back(id);
            *slot = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id, slot};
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

// A root on the heap that frees its operation as it completes, noting -id
// first: a detached operation's usual end.
template <class S>
struct freeing_root {
    using sigs = completions_of_t<S, empty_env>;

    struct rcvr_t : operation_handle<rcvr_t, freeing_root> {
        using base_t = operation_handle<rcvr_t, freeing_root>;
        using base_t::base_t;

      private:
        friend base_t;

        template <class Sig>
        constexpr static void* destination_for(freeing_root& self) noexcept {
            return self.st.storage.template destination<Sig>();
        }
        template <class Sig>
        TH_INLINE static no_operation resume(freeing_root& self TH_AND_DRIVER) noexcept {
            g_trace.push_back(-self.id);
            delete &self;
            return {};
        }
    };

    int                         id;
    root_state<sigs>            st;
    connect_result_t<S, rcvr_t> op;

    freeing_root(int i, S s) : id(i), op(th::connect(std::move(s), rcvr_t{this})) {}
    freeing_root(freeing_root&&) = delete;

    static void start_detached(int id, S s) {
        auto* r = new freeing_root(id, std::move(s));
        th::run_start(r->op);
    }
};

} // namespace th

using namespace th;

// The when_all case (repro_par).
static bool check_when_all() {
    serial_gate g;
    g_trace.clear();

    // The other operation, queued on g while the first child holds it.
    task other(then(locked(g, leaf{3}), [] { g_trace.push_back(-3); }));
    auto start_other = [](void* p) { static_cast<decltype(other)*>(p)->start(); };

    freeing_root<decltype(when_all(locked(g, poke{1, start_other, nullptr}), leaf{2}))>::
        start_detached(100, when_all(locked(g, poke{1, start_other, &other}), leaf{2}));

    // The first child (1) ran, queued the other (3) and handed it g; the
    // second (2) ran; the other's critical section ran before the when_all
    // completed (W before R), and the root freed its operation after that.
    bool ok = other.done() && g.idle();
    ok      = ok && index_of(1) == 0 && index_of(2) >= 0 && index_of(3) >= 0;
    ok      = ok && index_of(3) < index_of(-100) && index_of(-100) >= 0;
    return expect("when_all: W before R, nothing queued after the root freed", ok);
}

// The rw_gate case (repro_leftover).
static bool check_rw() {
    rw_gate       rg;
    serial_gate   g;
    erased_handle finish_w, finish_r2;
    g_trace.clear();

    task other(then(locked(g, leaf{3}), [] { g_trace.push_back(-3); }));
    auto start_other = [](void* p) { static_cast<decltype(other)*>(p)->start(); };

    task writer(then(write_locked(rg, manual{10, &finish_w}), [] { g_trace.push_back(-10); }));
    task r1(then(read_locked(rg, locked(g, poke{1, start_other, &other})),
                 [] { g_trace.push_back(-1); }));
    task r2(then(read_locked(rg, manual{2, &finish_r2}), [] { g_trace.push_back(-2); }));
    writer.start();
    r1.start(); // queued behind the writer
    r2.start(); // queued
    bool queued = !r1.done() && !r2.done() && g_trace == std::vector<int>{10};

    th::run(finish_w); // the writer releases to both readers
    bool mid = writer.done() && r1.done() && other.done() && !r2.done();
    th::run(finish_r2); // reader 2 releases, last

    bool ok = queued && mid && r2.done() && rg.idle() && g.idle();
    // The other operation's critical section ran before reader 1's
    // continuation; in DEFER and SLOT, so did reader 2's start (the nested modes run
    // reader 1 to its continuation before starting reader 2).
    ok = ok && index_of(1) < index_of(-1) && index_of(3) >= 0 && index_of(3) < index_of(-1);
#if TH_HAS_DEFERRER
    ok = ok && index_of(2) < index_of(-1);
#endif
    return expect("rw_gate: a reader's release over a queued node", ok);
}

extern "C" void on_alarm(int) {
    static const char msg[] = "timed out: the driver looped (a node queued twice)\n";
    (void)!write(2, msg, sizeof msg - 1);
    std::_Exit(1);
}

int main() {
    std::signal(SIGALRM, on_alarm);
    alarm(20);
    bool ok = check_when_all();
    ok      = check_rw() && ok;
    return ok ? 0 : 1;
}
