// The C++26 baselines' scenarios once each: the outcome checked, and what
// it cost in copies and moves, frame storage on the strand and heap
// allocations. Built with SLICE_COUNT, under ASan and UBSan where the
// compiler has them, once per C26_ALLOC.
//
//   checks_c26         the checks
//   checks_c26 fail    with std::allocator: what each of a few calls does
//                      when its n-th frame allocation fails, for every n
#include "c26_scenarios.hpp"

#include <cstdio>
#include <cstdlib>
#include <new>

// GCC 13 reports the aligned operator delete's free as mismatched with the
// aligned operator new, which it doesn't see through.
#if defined(__GNUC__) && !defined(__clang__)
    #pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

// stdexec's `function` allocates its frames with the aligned form.
// g_fail_at makes the allocation with that number fail, counting from 1.
static long g_heap = 0, g_fail_at = 0;
void* operator new(std::size_t n) {
    if (++g_heap == g_fail_at) {
        throw std::bad_alloc();
    }
    if (void* p = std::malloc(n ? n : 1)) {
        return p;
    }
    throw std::bad_alloc();
}
void* operator new(std::size_t n, std::align_val_t a) {
    if (++g_heap == g_fail_at) {
        throw std::bad_alloc();
    }
    std::size_t align = std::size_t(a);
    if (void* p = std::aligned_alloc(align, (n + align - 1) / align * align)) {
        return p;
    }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

using namespace scn26;

static std::string text(const yard::result& r) {
    return r ? text_of(*r) : std::string("error:not_found");
}
static std::string text(const value_t& v) { return text_of(v); }
static std::string text(const str& s) { return text_of(s); }

template <class Make>
static void measure_c26(Make make) {
    int which = -1;
    run_root(make, nullptr, &which);
}
template <class T>
static void measure_sync(T&&) {}

#define MEASURE_C(expr) measure_c26([&]([[maybe_unused]] th::strand* sp) { return expr; })
#define MEASURE_S(expr) measure_sync(expr)
#define CALL_C(expr) call26([&]([[maybe_unused]] th::strand* sp) { return expr; })
#define CALL_S(expr) text(expr)

#if !C26_ALLOC
// What a call does when its n-th allocation fails: where the failure
// surfaces, and as what. A task that declares no exception_ptr error ends
// the program when an exception escapes its body, so each probe runs in a
// child process.
template <class Make>
static std::string probe(Make make, long fail_at) {
    TH_INDETERMINATE alignas(std::max_align_t) std::byte stack[4096];
    th::strand                          sp(stack, sizeof stack);
    std::string                         text  = "(nothing)";
    root_state                          st{&sp, -1, &text};
    g_heap    = 0;
    g_fail_at = fail_at;
    const char* at = "the call that returns the sender";
    try {
        auto sndr = make(&sp);
        at        = "connect";
        auto op   = ex::connect(std::move(sndr), root_rcvr{&st});
        at        = "start";
        ex::start(op);
    } catch (const std::bad_alloc&) {
        g_fail_at = 0;
        return std::string("bad_alloc thrown from ") + at;
    }
    bool hit  = g_heap >= fail_at;
    g_fail_at = 0;
    if (!hit) {
        return ""; // fewer allocations than fail_at: nothing failed
    }
    return st.which == 0 ? "completes with the value " + text
         : st.which == 1 ? "completes with " + text
                         : std::string("completes with stopped");
}

#include <sys/wait.h>
#include <unistd.h>

template <class Make>
static void probe_all(const char* name, Make make) {
    std::printf("%s\n", name);
    for (long n = 1;; ++n) {
        int fds[2];
        if (pipe(fds) != 0) {
            std::abort();
        }
        std::fflush(stdout);
        pid_t child = fork();
        if (child == 0) {
            std::string r = probe(make, n);
            (void) !write(fds[1], r.data(), r.size());
            _exit(0);
        }
        close(fds[1]);
        char        buf[256];
        std::string r;
        for (ssize_t k; (k = read(fds[0], buf, sizeof buf)) > 0;) {
            r.append(buf, std::size_t(k));
        }
        close(fds[0]);
        int status = 0;
        waitpid(child, &status, 0);
        if (WIFSIGNALED(status)) {
            r = "the program is terminated";
        } else if (r.empty()) {
            break;
        }
        std::printf("  allocation %ld fails: %s\n", n, r.c_str());
    }
}

static int fail_main() {
    world26 w;
    std::printf("what a failed frame allocation does today (std::allocator)\n");
#define PROBE(expr) probe_all(#expr, [&]([[maybe_unused]] th::strand* sp) { return expr; })
    PROBE(w.fchain[2]->fetch(str("k1")));
    PROBE(w.fcold.get(str("k1")));
    PROBE(w.ftier.fetch(str("k2")));
    PROBE(w.fdflt.get_or(str("k9"), str("fallback")));
    PROBE(w.tchain[2]->fetch(str("k1")));
    PROBE(w.tcold.get(str("k1")));
#undef PROBE
    return 0;
}
#endif

int main(int argc, char**) {
#if !C26_ALLOC
    if (argc > 1) {
        return fail_main();
    }
#else
    (void) argc;
#endif
    world26 w;
    int     failed = 0;
    std::printf("the C++26 baselines, frames from %s\n",
                C26_ALLOC ? "the strand" : "std::allocator");
    std::printf("%-26s %-6s %9s %9s %7s %5s\n", "scenario", "ok", "key c/m", "val c/m", "frames",
                "heap");
#define X(name, expect, kind, expr)                                                     \
    {                                                                                   \
        std::string got = CALL_##kind(expr);                                            \
        bool        ok  = got == expect;                                                \
        if (!ok) {                                                                      \
            ++failed;                                                                   \
            std::printf("FAIL %s: got %s, expected %s\n", #name, got.c_str(), expect); \
        }                                                                               \
        str::reset();                                                                   \
        th::g_frame_high = 0;                                                           \
        g_heap           = 0;                                                           \
        MEASURE_##kind(expr);                                                           \
        std::printf("%-26s %-6s %4ld/%-4ld %4ld/%-4ld %6zuB %5ld\n", #name,              \
                    ok ? "yes" : "NO", str::key_copies, str::key_moves, str::val_copies, \
                    str::val_moves, th::g_frame_high, g_heap);                          \
    }
    C26_SCENARIOS(X)
#undef X
    if (th::g_frame_bytes != 0) {
        std::printf("FAIL: %zu bytes of frames left on the strand\n", th::g_frame_bytes);
        ++failed;
    }
    std::printf(failed ? "%d FAILED\n" : "all pass\n", failed);
    return failed ? 1 : 0;
}
