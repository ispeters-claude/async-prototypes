// The caller chooses what a failed push does (SLICE_PUSH_THROWS with
// SLICE_PUSH_POLICY, and SLICE_COUNT). The same call, a chain of 40 layers
// that needs more than the root's 4 KiB of async stack, from roots whose
// environments offer different frame allocators: one that grows, one that
// is capped and reports, and one that is capped and doesn't. What the call
// completes with is computed from the environment it's connected in.
#include "scenarios.hpp"

#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>

using namespace scn;

namespace {

int failed = 0;

void expect(const char* what, const std::string& got, const char* want) {
    bool ok = got == want;
    std::printf("%-58s %s%s\n", what, got.c_str(), ok ? "" : "   FAIL");
    failed += !ok;
}

template <class Env, class S, class Prepare>
std::string call_in(S&& s, Prepare prepare) {
    std::string r;
    run_slice_in<Env>(std::forward<S>(s), [&](auto& st) { r = outcome(st); }, prepare);
    return r;
}

template <class Sig, class Sigs>
constexpr bool has_sig = th::index_in<Sig, th::as_list_t<Sigs>> < th::size_of<th::as_list_t<Sigs>>;

// The completions are the declared ones in an environment whose allocator
// doesn't report, and one more in an environment whose allocator does.
using failure = set_error_t(std::exception_ptr);
static_assert(!has_sig<failure, completions_of_t<fetch_fn, root_env>>);
static_assert(has_sig<failure, completions_of_t<fetch_fn, reporting_root_env>>);
static_assert(th::size_of<th::as_list_t<completions_of_t<fetch_fn, root_env>>> == 2);
static_assert(th::size_of<th::as_list_t<completions_of_t<fetch_fn, reporting_root_env>>> == 3);
// Statically composed code above a `function` sees the same.
template <class Env>
using or_else_sigs = completions_of_t<decltype(upon_error(std::declval<fetch_fn>(),
                                                          [](auto) noexcept { return str(); })),
                                      Env>;
static_assert(th::size_of<th::as_list_t<or_else_sigs<root_env>>> == 1);

} // namespace

int main() {
    world w;
    auto  deep  = [&] { return w.chain_deep[39]->fetch(str("k1")); };
    auto  grow  = [](th::strand&) {};
    auto  capped_reporting = [](th::strand& sp) {
        sp.cap();
        sp.report_failures();
    };

    expect("grows, doesn't report: 40 layers", call_in<root_env>(deep(), grow), "value-one");
    expect("grows, reports: 40 layers", call_in<reporting_root_env>(deep(), grow), "value-one");
    long before = 0;
    for (auto* p : w.chain_deep) {
        before += p->calls;
    }
    expect("capped, reports: 40 layers",
           call_in<reporting_root_env>(deep(), capped_reporting),
           "error:bad_alloc");
    long ran = -before;
    for (auto* p : w.chain_deep) {
        ran += p->calls;
    }
    std::printf("  layers that had run when the push failed: %ld\n", ran);
    expect("capped, reports: 8 layers, which fit",
           call_in<reporting_root_env>(w.chain[7]->fetch(str("k1")), capped_reporting),
           "value-one");
    if (th::g_frame_bytes != 0) {
        std::printf("FAIL: %zu bytes of frames left on the async stack\n", th::g_frame_bytes);
        ++failed;
    }

    // Capped and not reporting: the program ends, as it does when the
    // machine stack overflows. In a child process.
    std::fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        std::fclose(stderr);
        call_in<root_env>(deep(), [](th::strand& sp) { sp.cap(); });
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    expect("capped, doesn't report: 40 layers",
           WIFSIGNALED(status) ? "terminated" : "exited",
           "terminated");

    std::printf(failed ? "%d FAILED\n" : "all pass\n", failed);
    return failed ? 1 : 0;
}
