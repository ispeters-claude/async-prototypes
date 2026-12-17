// Checks of what the spine's scenarios don't reach (extra.hpp, fork.hpp):
// three of P4014R2's examples as direct-style functions, a completion on
// another thread, forks with a strand each, and a stop request crossing a
// `function`. With SLICE_COUNT it also checks frame storage; without it
// nothing shared is counted, which is the build for ThreadSanitizer.
#include "extra.hpp"
#include "scenarios.hpp"

#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace scn;

namespace {

int failed = 0;

void expect(const char* what, const std::string& got, const std::string& want) {
    bool ok = got == want;
    std::printf("%-58s %s%s\n", what, got.c_str(), ok ? "" : "   FAIL");
    failed += !ok;
}
void expect(const char* what, long got, long want) {
    expect(what, std::to_string(got), std::to_string(want));
}

// A root that can be completed from another thread, and waited for.
template <class Sigs>
struct waiting_state : slice_root_state<Sigs> {
    using slice_root_state<Sigs>::slice_root_state;
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    done = false;
    std::thread::id         completed_on;
};
template <class Sigs>
struct waiting_rcvr : operation_handle<waiting_rcvr<Sigs>, waiting_state<Sigs>> {
    using state_t = waiting_state<Sigs>;
    using base_t  = operation_handle<waiting_rcvr, state_t>;
    explicit waiting_rcvr(state_t* s) noexcept : base_t(s) {}

  private:
    friend base_t;
    TH_INLINE static root_env env_for(state_t& self) noexcept { return {self.sp}; }
    template <class Sig>
    TH_INLINE static void* destination_for(state_t& self) noexcept {
        return self.storage.template destination<Sig>();
    }
    template <class Sig>
    static no_operation resume(state_t& self TH_AND_DRIVER) noexcept {
        self.which        = int(index_in<Sig, typename state_t::list>);
        self.completed_on = std::this_thread::get_id();
        std::lock_guard lock(self.mutex); // notified under the lock: see task_queue
        self.done = true;
        self.cv.notify_one();
        return {};
    }
};

template <class State>
std::string describe(State& st) {
    std::string r = outcome(st);
    using list    = typename State::list;
    for_each_index<size_of<list>>([&]<std::size_t I>() {
        using Sig = nth_t<I, list>;
        if (st.which != int(I)) {
            return;
        }
        if constexpr (same_as<Sig, set_value_t(const node*)>) {
            const node* n = st.template get<Sig>();
            r             = n ? "node:" + std::to_string(n->value) : "(none)";
        } else if constexpr (same_as<Sig, set_value_t(std::size_t)>) {
            r = std::to_string(st.template get<Sig>());
        }
    });
    return r;
}

struct result {
    std::string     text;
    std::thread::id completed_on;
    std::size_t     frames; // frame storage's high-water mark (one thread only)
    long            slabs;
    bool            root_empty; // nothing left on the root's strand
};

// Connect s to a waiting root, start it, call drive(), wait for the
// completion.
template <class S, class Drive>
result run_waiting(S&& s, Drive drive) {
    TH_INDETERMINATE alignas(std::max_align_t) std::byte stack[4096];
    strand                              sp(stack, sizeof stack);
    using Sigs = completions_of_t<S, root_env>;
    waiting_state<Sigs> st(&sp);
#ifdef SLICE_COUNT
    th::g_frame_high  = 0;
    th::g_slab_allocs = 0;
#endif
    result r{};
    {
        auto op = th::connect(std::forward<S>(s), waiting_rcvr<Sigs>(&st));
        th::run_start(op);
        drive();
        std::unique_lock lock(st.mutex);
        st.cv.wait(lock, [&] { return st.done; });
    }
    r.root_empty   = sp.empty();
    r.text         = describe(st);
    r.completed_on = st.completed_on;
#ifdef SLICE_COUNT
    r.frames = th::g_frame_high;
    r.slabs  = th::g_slab_allocs;
#endif
    return r;
}
template <class S>
result run_here(S&& s) {
    return run_waiting(std::forward<S>(s), [] { g_loop.drain(); });
}

// ---- P4014R2 14.2: retry ---------------------------------------------------
void retry_checks() {
    std::printf("retry (P4014R2 14.2)\n");
    mem5_store mem;
    mem.data["k1"] = "value-five";
    flaky5_store flaky(&mem);
    retry_store  retry(&flaky);

    auto first = run_here(retry.fetch(str("k1")));
    expect("no failure", first.text, "value-five");
    expect("  retries", retry.retries, 0);

    flaky.failures_left = 3;
    auto third          = run_here(retry.fetch(str("k1")));
    expect("three failures, then the value", third.text, "value-five");
    expect("  retries", retry.retries, 3);

    flaky.failures_left = 500;
    retry.retries       = 0;
    auto many           = run_here(retry.fetch(str("k1")));
    expect("500 failures, then the value", many.text, "value-five");
    expect("  retries", retry.retries, 500);
    expect("  frame storage is what one attempt needs",
           long(many.frames),
           long(first.frames));
    expect("  slabs", many.slabs, 0);

    retry.retries = 0;
    expect("stopped isn't an error: it passes through",
           run_here(retry.fetch(str("k-stop"))).text,
           "stopped");
    expect("  retries", retry.retries, 0);
}

// ---- P4014R2 14.1: the backtracker ------------------------------------------
const node* build(std::vector<std::unique_ptr<node>>& pool, int depth, int& next) {
    if (depth == 0) {
        return nullptr;
    }
    auto* n  = pool.emplace_back(new node{0, nullptr, nullptr}).get();
    n->left  = build(pool, depth - 1, next);
    n->value = next++; // in-order numbering
    n->right = build(pool, depth - 1, next);
    return n;
}
void backtrack_checks() {
    std::printf("the backtracker (P4014R2 14.1)\n");
    std::vector<std::unique_ptr<node>> pool;
    int                                next = 0;
    const node* root = build(pool, 10, next); // 1023 nodes, 0..1022

    tree_search last(1022), absent(5000), first(0);
    auto        r = run_here(last.search(root));
    expect("the last node in order, depth 10", r.text, "node:1022");
    expect("  slabs", r.slabs, 0);
    r = run_here(absent.search(root));
    expect("a value that isn't there", r.text, "(none)");
    expect("  calls: every node and every null child", absent.visits, 2047);
    std::printf("  frame storage, 10 levels: %zu B\n", r.frames);
    expect("the first node in order", run_here(first.search(root)).text, "node:0");
    expect("  calls", first.visits, 10);

    // A list 300 deep to the left: more frames than the root's 4 KiB.
    std::vector<std::unique_ptr<node>> list;
    const node*                        head = nullptr;
    for (int i = 0; i < 300; ++i) {
        head = list.emplace_back(new node{i, head, nullptr}).get();
    }
    tree_search deep(0);
    r = run_here(deep.search(head));
    expect("300 levels deep", r.text, "node:0");
    std::printf("  frame storage, 300 levels: %zu B, %ld slabs\n", r.frames, r.slabs);
}

// ---- P4014R2 12.10: a compound result ---------------------------------------
void compound_checks() {
    std::printf("a compound result (P4014R2 12.10)\n");
    reader rd;
    expect("read succeeds: the count", run_here(rd.read_or_zero(3)).text, "100");
    expect("read fails: zero", run_here(rd.read_or_zero(4)).text, "0");
}

// ---- a completion on another thread ------------------------------------------
void thread_checks() {
    std::printf("a completion on another thread\n");
    thread_pool pool(1);
    slow5_store slow(pool.get_scheduler().queue);
    slow.data["k1"] = "value-five";
    pass5_store one(&slow), two(&one);

    auto r = run_waiting(two.fetch(str("k1")), [] {});
    expect("two layers over a leaf on a pool's thread", r.text, "value-five");
    expect("  completed on the pool's thread",
           long(r.completed_on != std::this_thread::get_id()),
           1);
    r = run_waiting(two.fetch(str("k9")), [] {});
    expect("  and its typed error", r.text, "error:not_found");
}

// ---- forks: P4014R2 13.1's three sensors --------------------------------------
void fork_checks() {
    std::printf("forks, each on a strand of its own (P4014R2 13.1)\n");
    thread_pool lidar_ctx(1), radar_ctx(1), camera_ctx(1);
    slow5_store lidar(lidar_ctx.get_scheduler().queue),
        radar(radar_ctx.get_scheduler().queue), camera(camera_ctx.get_scheduler().queue);
    lidar.data["k1"]  = "lidar";
    radar.data["k1"]  = "radar";
    camera.data["k1"] = "camera";
    pass5_store l1(&lidar), r1(&radar), c1(&camera);

    auto fused = [&](const char* key) {
        return then(when_all(own_strand(l1.fetch(str(key))),
                             own_strand(r1.fetch(str(key))),
                             own_strand(c1.fetch(str(key)))),
                    [](str a, str b, str c) noexcept {
                        return int(text(a).size() + text(b).size() + text(c).size());
                    });
    };
    int wrong = 0;
    for (int i = 0; i < 2000; ++i) {
        wrong += run_waiting(fused("k1"), [] {}).text != "16";
    }
    expect("three sensors on three contexts, 2000 times: wrong answers", wrong, 0);
    // (The frame counters are one thread's; each fork checks that its own
    // strand is empty when it completes.)
    auto r = run_waiting(fused("k1"), [] {});
    expect("  the root's strand is empty afterwards", long(r.root_empty), 1);
    expect("one sensor fails: the error",
           run_waiting(fused("k9"), [] {}).text,
           "error:not_found");
}

// ---- a stop request crossing a `function` -------------------------------------
void stop_checks() {
    std::printf("a stop request crossing a function\n");
    run_loop    loop; // drained by hand, so the order is fixed
    mem5_store  fast;
    slow5_store slow(loop.get_scheduler().queue);
    slow.data["k1"] = "value-five";
    pass5_store fast1(&fast), slow1(&slow), slow2(&slow1);

    // The first child fails at once; the second is still queued, two
    // `function`s below the when_all that asks it to stop.
    auto r = run_waiting(when_all(own_strand(fast1.fetch(str("k-timeout"))),
                                  own_strand(slow2.fetch(str("k1")))),
                         [&] {
                             loop.finish();
                             loop.run();
                         });
    expect("when_all of a failure and a queued call", r.text, "error:timed_out:5");
    expect("  the leaf ran", slow.ran.load(), 1);
    expect("  and saw the stop request", slow.stops_seen.load(), 1);
}

} // namespace

int main() {
    retry_checks();
    backtrack_checks();
    compound_checks();
#ifdef SLICE_COUNT
    if (th::g_frame_bytes != 0) {
        std::printf("FAIL: %zu bytes of frames left on a strand\n", th::g_frame_bytes);
        ++failed;
    }
#endif
    // From here on frames are pushed on several threads, and the counters,
    // which aren't atomic, mean nothing.
    thread_checks();
    fork_checks();
    stop_checks();
    std::printf(failed ? "%d FAILED\n" : "all pass\n", failed);
    return failed ? 1 : 0;
}
