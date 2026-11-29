// The C++26 baselines' workloads (c26.hpp), shared by checks.cpp and
// bench_c26.cpp: scenarios.hpp's calls again, through coroutines returning
// task (tk_) and through P4223R2's `function` over composed senders (fn_).
//
// They're apart from scenarios.hpp so that bench.cpp, which holds the
// slice's own scenarios, doesn't include stdexec's algorithms: with them in
// the same translation unit GCC stopped inlining std::string's constructor
// into every scenario, the slice's included, which cost each call 76
// instructions and two indirect branches for the key it builds. The ctl_
// scenarios are the synchronous yardstick's, compiled beside the baselines,
// to show what that costs them here.
#pragma once
#include "c26.hpp"
#include "sync.hpp"

#include <string>
#include <vector>

namespace scn26 {

namespace ex = STDEXEC;
using namespace c26;

// A baseline's call: make(sp) returns the sender, given the root's strand.
template <class Make>
std::string call26(Make make) {
    std::string r     = "(nothing)";
    int         which = -1;
    run_root(make, &r, &which);
    return which == 2 ? std::string("stopped") : r;
}

struct world26 {
    tk::mem_store                tmem, tmem_b;
    tk::cache                    twarm{&tmem}, tcold{&tmem, false};
    tk::two_tier                 ttier{&tmem, &tmem_b};
    tk::with_default             tdflt{&tmem};
    std::vector<tk::pass_store*> tchain; // tchain[i] is i + 1 layers over tmem

    fn::mem_store                fmem, fmem_b;
    fn::cache                    fwarm{&fmem}, fcold{&fmem, false};
    fn::two_tier                 ftier{&fmem, &fmem_b};
    fn::with_default             fdflt{&fmem};
    std::vector<fn::pass_store*> fchain;

    yard::mem_store                ymem;
    yard::cache                    ywarm{&ymem};
    yard::with_default             ydflt{&ymem};
    std::vector<yard::pass_store*> ychain;

    world26() {
        tmem.data["k1"] = fmem.data["k1"] = ymem.data["k1"] = "value-one";
        tmem_b.data["k1"] = fmem_b.data["k1"] = "other-one";
        tmem_b.data["k2"] = fmem_b.data["k2"] = "value-two";
        const tk::kv_store*   tbelow = &tmem;
        const fn::kv_store*   fbelow = &fmem;
        const yard::kv_store* ybelow = &ymem;
        for (int i = 0; i < 8; ++i) {
            tchain.push_back(new tk::pass_store(tbelow));
            tbelow = tchain.back();
            fchain.push_back(new fn::pass_store(fbelow));
            fbelow = fchain.back();
            ychain.push_back(new yard::pass_store(ybelow));
            ybelow = ychain.back();
        }
        // warm the caches
        call26([&]([[maybe_unused]] th::strand* sp) {
            return twarm.get(C26_ROOT_ALLOC_ARG(sp) str("k1"));
        });
        call26([&](th::strand*) { return fwarm.get(str("k1")); });
        ywarm.get(str("k1"));
    }
    world26(const world26&) = delete;
    ~world26() {
        for (auto* p : tchain) {
            delete p;
        }
        for (auto* p : fchain) {
            delete p;
        }
        for (auto* p : ychain) {
            delete p;
        }
    }
};

// X(name, expected outcome, kind, expr): C is a C++26 sender, run from a
// C++26 root, and S a synchronous call. expr is written in terms of a
// world26 w and, for C, the root's strand sp. TKA is the allocator a
// coroutine is handed in the strand build, and nothing otherwise.
#define TKA C26_ROOT_ALLOC_ARG(sp)
// clang-format off
#define C26_SCENARIOS(X) \
    /* the root alone */ \
    X(c26_root_just,      "7",               C, ex::just(7)) \
    /* coroutines returning task */ \
    X(tk_get_hit,         "value-one",       C, w.twarm.get(TKA str("k1"))) \
    X(tk_get_miss,        "value-one",       C, w.tcold.get(TKA str("k1"))) \
    X(tk_get_or_value,    "value-one",       C, w.tdflt.get_or(TKA str("k1"), str("fallback"))) \
    X(tk_get_or_error,    "fallback",        C, w.tdflt.get_or(TKA str("k9"), str("fallback"))) \
    X(tk_tier_primary,    "value-one",       C, w.ttier.fetch(TKA str("k1"))) \
    X(tk_tier_secondary,  "value-two",       C, w.ttier.fetch(TKA str("k2"))) \
    X(tk_tier_error,      "error:not_found", C, w.ttier.fetch(TKA str("k9"))) \
    X(tk_tier_get_secondary, "value-two",    C, w.ttier.get(TKA str("k2"))) \
    X(tk_pass1_value,     "value-one",       C, w.tchain[0]->fetch(TKA str("k1"))) \
    X(tk_pass2_value,     "value-one",       C, w.tchain[1]->fetch(TKA str("k1"))) \
    X(tk_pass4_value,     "value-one",       C, w.tchain[3]->fetch(TKA str("k1"))) \
    X(tk_pass8_value,     "value-one",       C, w.tchain[7]->fetch(TKA str("k1"))) \
    X(tk_pass1_error,     "error:not_found", C, w.tchain[0]->fetch(TKA str("k9"))) \
    X(tk_pass8_error,     "error:not_found", C, w.tchain[7]->fetch(TKA str("k9"))) \
    X(tk_pass8_get,       "value-one",       C, w.tchain[7]->get(TKA str("k1"))) \
    /* P4223R2's function over composed senders */ \
    X(fn_get_hit,         "value-one",       C, w.fwarm.get(str("k1"))) \
    X(fn_get_miss,        "value-one",       C, w.fcold.get(str("k1"))) \
    X(fn_get_or_value,    "value-one",       C, w.fdflt.get_or(str("k1"), str("fallback"))) \
    X(fn_get_or_error,    "fallback",        C, w.fdflt.get_or(str("k9"), str("fallback"))) \
    X(fn_tier_primary,    "value-one",       C, w.ftier.fetch(str("k1"))) \
    X(fn_tier_secondary,  "value-two",       C, w.ftier.fetch(str("k2"))) \
    X(fn_tier_error,      "error:not_found", C, w.ftier.fetch(str("k9"))) \
    X(fn_tier_get_secondary, "value-two",    C, w.ftier.get(str("k2"))) \
    X(fn_pass1_value,     "value-one",       C, w.fchain[0]->fetch(str("k1"))) \
    X(fn_pass2_value,     "value-one",       C, w.fchain[1]->fetch(str("k1"))) \
    X(fn_pass4_value,     "value-one",       C, w.fchain[3]->fetch(str("k1"))) \
    X(fn_pass8_value,     "value-one",       C, w.fchain[7]->fetch(str("k1"))) \
    X(fn_pass1_error,     "error:not_found", C, w.fchain[0]->fetch(str("k9"))) \
    X(fn_pass8_error,     "error:not_found", C, w.fchain[7]->fetch(str("k9"))) \
    X(fn_pass8_get,       "value-one",       C, w.fchain[7]->get(str("k1"))) \
    /* the synchronous yardstick again, compiled in this translation unit */ \
    X(ctl_sync_get_hit,   "value-one",       S, w.ywarm.get(str("k1"))) \
    X(ctl_sync_get_or_value, "value-one",    S, w.ydflt.get_or(str("k1"), str("fallback"))) \
    X(ctl_sync_pass8_value, "value-one",     S, w.ychain[7]->fetch(str("k1")))
// clang-format on

} // namespace scn26
