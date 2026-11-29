// What a call does when a frame allocation fails, in the build where a push
// reports failure (SLICE_PUSH_THROWS, with SLICE_COUNT for the fault
// injection): each of a call's pushes is made to fail in turn, and the
// outcome is reported with what had already run and what was left behind.
#include "scenarios.hpp"

#include <cstdio>

using namespace scn;

namespace {

int failed = 0;

long calls_in(const world& w) {
    long n = 0;
    for (auto* p : w.chain) {
        n += p->calls;
    }
    for (auto* p : w.chain_deferred) {
        n += p->calls;
    }
    eager_chain& e = eager_of(const_cast<world&>(w));
    return n + e.one.calls + e.two.calls + e.three.calls;
}

template <class Sig>
constexpr bool is_value = false;
template <class... As>
constexpr bool is_value<set_value_t(As...)> = true;

// The outcome of a root's completion, whatever its values are.
template <class State>
std::string any_outcome(State& st) {
    std::string r = outcome(st);
    if (r != "(unexpected completion)") {
        return r;
    }
    using list = typename State::list;
    for_each_index<size_of<list>>([&]<std::size_t I>() {
        if (st.which == int(I) && is_value<nth_t<I, list>>) {
            r = "a value";
        }
    });
    return r;
}

template <class Make>
void probe(const char* name, world& w, Make make) {
    std::printf("%s\n", name);
    for (long n = 1;; ++n) {
        long before        = calls_in(w);
        th::g_pushes       = 0;
        th::g_fail_push_at = n;
        th::g_starts       = 0;
        std::string r;
#ifdef SLICE_PUSH_POLICY
        // The caller chooses: this root's frame allocator reports.
        run_slice_in<reporting_root_env>(
            make(), [&](auto& st) { r = any_outcome(st); },
            [](th::strand& sp) { sp.report_failures(); });
#elif defined(SLICE_ALLOC_CONNECT) && SLICE_ALLOC_CONNECT == 1
        try {
            run_slice(make(), [&](auto& st) { r = any_outcome(st); });
        } catch (const std::bad_alloc&) {
            r = "bad_alloc thrown from the root's connect";
        }
#else
        run_slice(make(), [&](auto& st) { r = any_outcome(st); });
#endif
        bool hit           = th::g_pushes >= n;
        th::g_fail_push_at = 0;
        if (th::g_frame_bytes != 0) {
            std::printf("FAIL: %zu bytes of frames left on the strand\n", th::g_frame_bytes);
            th::g_frame_bytes = 0;
            ++failed;
        }
        if (!hit) {
            std::printf("  no failure (%ld pushes): %s; %ld layers ran\n", th::g_pushes, r.c_str(),
                        calls_in(w) - before);
            break;
        }
#if defined(SLICE_PUSH_ABANDON)
        const char* expected = "abandoned";
#elif defined(SLICE_PUSH_FAILURE_TYPED) || defined(SLICE_PUSH_RETURNS)
        const char* expected = "error:stack_exhaustion";
#else
        const char* expected = "error:bad_alloc";
#endif
        if (r != expected && r != "bad_alloc thrown from the root's connect") {
            std::printf("FAIL: push %ld failed and the call completed with %s\n", n, r.c_str());
            ++failed;
        }
        std::printf("  push %ld fails: %s; %ld layers' own code had run, %ld functions started\n", n,
                    r.c_str(), calls_in(w) - before, th::g_starts);
    }
}

} // namespace

int main() {
    world w;
    std::printf("each of a call's pushes failing in turn\n");
#define PROBE(expr) probe(#expr, w, [&] { return expr; })
    PROBE(w.chain[2]->fetch(str("k1")));
    PROBE(w.chain_deferred[2]->fetch(str("k1")));
    PROBE(w.cold.get(str("k1")));
    PROBE(w.cold_deferred.get(str("k1")));
    PROBE(w.tier.fetch(str("k2")));
    PROBE(w.tier_deferred.fetch(str("k2")));
    PROBE(w.dflt.get_or(str("k9"), str("fallback")));
    PROBE(eager_of(w).three.fetch(str("k1")));
#if !defined(SLICE_PUSH_ABANDON) && !defined(SLICE_ALLOC_CONNECT)
    // when_all has no abandon: its other children would have to finish first.
    // And with frames allocated in connect its children's frames are all
    // pushed before any starts, so the first to complete would pop the rest.
    PROBE(when_all(w.chain[0]->fetch(str("k1")), w.chain[1]->fetch(str("k1"))));
#endif
#undef PROBE
    std::printf(failed ? "%d FAILED\n" : "all pass\n", failed);
    return failed ? 1 : 0;
}
