// The C binding's out-of-line verbs (th_c.h), and the layout checks that
// make C's handles and nodes the C++ side's. DEFER only.
#include "th_c.h"

#include "handle.hpp"

#include <cstddef>

#if TH_MODE != TH_DEFER
    #error "the C binding is the deferral protocol's: DEFER only"
#endif

static_assert(sizeof(th_handle) == sizeof(th::erased_handle));
static_assert(alignof(th_handle) == alignof(th::erased_handle));
static_assert(sizeof(th_deferral) == sizeof(th::deferral));
static_assert(alignof(th_deferral) == alignof(th::deferral));
static_assert(offsetof(th_deferral, then) == offsetof(th::deferral, then));
static_assert(std::is_trivially_copyable_v<th::erased_handle>); // returned in registers

namespace {
th::deferrer& cxx(th_deferrer* d) noexcept { return *reinterpret_cast<th::deferrer*>(d); }
th::deferral& cxx(th_deferral* n) noexcept { return *reinterpret_cast<th::deferral*>(n); }
} // namespace

extern "C" {

void th_push_back(th_deferrer* d, th_deferral* n) { cxx(d).push_back(cxx(n)); }
void th_push_front(th_deferrer* d, th_deferral* n) { cxx(d).push_front(cxx(n)); }
const void* th_context(const th_deferrer* d) {
    return reinterpret_cast<const th::deferrer*>(d)->context();
}
void th_run(th_handle h) {
    // Through void(*)(): see c_binding.hpp on calling between the two types.
    auto fn = reinterpret_cast<th::erased_handle::fn_t>(reinterpret_cast<void (*)()>(h.fn));
    th::run(th::erased_handle(fn, h.data));
}

} // extern "C"
