// The async stack: a basic library implementation.
//
// A strand is one sequential path's stack of frames. Frames are pushed and
// popped in LIFO order, in slabs: the first slab is storage the strand's
// owner provides (a root keeps it on the machine stack), and further slabs
// come from operator new when a push doesn't fit, and are freed when the
// last frame in them is popped. The specification would say only that the
// async stack is LIFO storage reached through the frame allocator; this is
// one permitted implementation, and the machine stack is another.
//
// What a push does when the current slab has no room is the strand's
// policy. By default it grows: another slab from operator new. A capped
// strand doesn't grow past its first slab, and its push then fails. How a
// failed push is reported is fixed for the build, since it's a property of
// the allocator's type that a `function` asks about:
//   by default         push is noexcept, and a failure ends the program
//   SLICE_PUSH_THROWS  push throws std::bad_alloc, and `function` reports it
//                      to the caller as set_error(std::exception_ptr)
//   SLICE_PUSH_RETURNS push is noexcept and returns null, and `function`
//                      reports it as set_error(stack_exhaustion)
//   SLICE_PUSH_ABANDON push throws, and the failure is no completion: every
//                      record has one more entry, abandon, that unwinds the
//                      callers to the root (function.hpp)
// With SLICE_PUSH_THROWS, SLICE_PUSH_FAILURE_TYPED changes what's reported
// to set_error(stack_exhaustion), and SLICE_PUSH_POLICY lets the caller
// choose: a strand terminates on a failed push unless it's told to report
// (report_failures()), and an environment says which kind it offers by the
// type of its frame allocator (`reporting`, below).
//
// The cursor is the frame allocator: get_frame_allocator(env) answers with
// the strand, whose interface is push and pop. There is no separate cursor
// query.
#pragma once
#include "env.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <utility>

namespace th {

#if defined(SLICE_PUSH_THROWS) || defined(SLICE_PUSH_ABANDON)
    #define SLICE_PUSH_NOEXCEPT
inline constexpr bool push_throws = true;
#else
    #define SLICE_PUSH_NOEXCEPT noexcept
inline constexpr bool push_throws = false;
#endif
#if defined(SLICE_PUSH_THROWS) + defined(SLICE_PUSH_RETURNS) + defined(SLICE_PUSH_ABANDON) > 1
    #error "one way of reporting a failed push at a time"
#endif
// TAIL mode is built for the default configuration only: a push that can't
// fail, frames allocated at start, no defaulted completion function.
#if TH_MODE == TH_TAIL &&                                           \
    (defined(SLICE_PUSH_THROWS) || defined(SLICE_PUSH_RETURNS) ||   \
     defined(SLICE_PUSH_ABANDON) || defined(SLICE_ALLOC_CONNECT) || \
     defined(SLICE_PUSH_POLICY) || (defined(TH_SET_VALUE_CPO) && TH_SET_VALUE_CPO))
    #error "TAIL mode isn't built with this configuration"
#endif

// What a failed push is reported as where it's reported by type.
struct stack_exhaustion : std::bad_alloc {
    const char* what() const noexcept override { return "async stack exhausted"; }
};

// SLICE_ALLOC_CONNECT moves frame allocation from start to connect, for
// comparison (function.hpp): 1 throws a failure from connect, 2 keeps it
// for start to report as a completion.
#ifdef SLICE_ALLOC_CONNECT
    #if !defined(SLICE_PUSH_THROWS) || defined(SLICE_PUSH_POLICY) || defined(SLICE_PUSH_FAILURE_TYPED)
        #error "SLICE_ALLOC_CONNECT is built on SLICE_PUSH_THROWS alone"
    #endif
#endif

#ifdef SLICE_COUNT
// `function`s started, for the checks.
inline long g_starts = 0;
// Heap allocations made by slabs, and the high-water mark of frame storage.
inline long        g_slab_allocs = 0;
inline std::size_t g_frame_bytes = 0, g_frame_high = 0;
// The checks' fault injection: the push with this number fails, counting
// from 1 since g_pushes was last zeroed. Only the counting builds have it,
// so the bench's push is the plain one.
inline long g_pushes = 0, g_fail_push_at = 0;
#endif

#ifdef SLICE_PUSH_RETURNS
    #define SLICE_PUSH_FAIL return nullptr
#else
    #define SLICE_PUSH_FAIL fail()
#endif

// SLICE_STACK_DEPTH: the lowest machine stack address seen at a leaf (on the
// way into a call) and in a caller's resume function (on the way out), for
// stack_depth.cpp.
#ifdef SLICE_STACK_DEPTH
inline std::uintptr_t g_sp_low_in = ~std::uintptr_t(0), g_sp_low_out = ~std::uintptr_t(0);
    #define SLICE_NOTE_STACK(which)                                                \
        do {                                                                       \
            auto at_ = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)); \
            if (at_ < th::g_sp_low_##which) {                                      \
                th::g_sp_low_##which = at_;                                        \
            }                                                                      \
        } while (false)
#else
    #define SLICE_NOTE_STACK(which) ((void)0)
#endif

class strand {
  public:
    // A strand over storage of n bytes that the owner provides and keeps
    // alive at least as long as the strand.
    strand(void* storage, std::size_t n) noexcept
        : first_{nullptr, static_cast<std::byte*>(storage), n, nullptr},
          cur_(&first_),
          top_(first_.base) {}
    strand(strand&&) = delete;
    ~strand() {
        while (cur_ != &first_) {
            pop_slab();
        }
    }

    // A capped strand never grows past the storage it was given. (The flag
    // is the first slab's prev_top, which nothing else reads, so that an
    // uncapped strand costs its owner nothing more to set up.)
    void cap() noexcept { first_.prev_top = first_.base; }

#ifdef SLICE_PUSH_POLICY
    // The policy the strand's owner chose: report a failed push to whoever
    // pushed. Otherwise it ends the program.
    void report_failures() noexcept { reports_ = true; }
#endif
#ifdef SLICE_PUSH_ABANDON
    // Why the call in progress is being abandoned.
    std::exception_ptr abandoned;
#endif
#if defined(SLICE_ALLOC_CONNECT) && SLICE_ALLOC_CONNECT == 2
    // A frame allocation that failed in a connect, kept for its start.
    std::exception_ptr pending;
#endif

    // Storage for a frame of `size` bytes aligned to `align`.
    void* push(std::size_t size, std::size_t align) SLICE_PUSH_NOEXCEPT {
#ifdef SLICE_COUNT
        if (++g_pushes == g_fail_push_at) {
            SLICE_PUSH_FAIL;
        }
#endif
        auto*       at   = align_up(top_, align);
        std::size_t used = std::size_t(at - cur_->base) + size;
        if (used > cur_->size) [[unlikely]] {
            if (first_.prev_top != nullptr) {
                SLICE_PUSH_FAIL;
            }
            push_slab(size + align);
            at = align_up(top_, align);
        }
#ifdef SLICE_COUNT
        g_frame_bytes += std::size_t(at + size - top_);
        if (g_frame_bytes > g_frame_high) {
            g_frame_high = g_frame_bytes;
        }
#endif
        top_ = at + size;
        return at;
    }

    // A mark to pop back to: everything pushed after it goes at once.
    void* top() const noexcept { return top_; }
    void  pop_to(void* mark) noexcept {
        auto* m = static_cast<std::byte*>(mark);
        while (m < cur_->base || m > cur_->base + cur_->size) [[unlikely]] {
#ifdef SLICE_COUNT
            g_frame_bytes -= std::size_t(top_ - cur_->base);
#endif
            pop_slab();
        }
#ifdef SLICE_COUNT
        g_frame_bytes -= std::size_t(top_ - m);
#endif
        top_ = m;
    }

    // Whether every frame has been popped.
    bool empty() const noexcept { return cur_ == &first_ && top_ == first_.base; }

  private:
    struct slab {
        slab*       prev;
        std::byte*  base;
        std::size_t size;
        std::byte*  prev_top; // the previous slab's top when this one was pushed
    };

    static std::byte* align_up(std::byte* p, std::size_t a) noexcept {
        auto v = reinterpret_cast<std::uintptr_t>(p);
        return reinterpret_cast<std::byte*>((v + a - 1) & ~std::uintptr_t(a - 1));
    }

    static constexpr std::size_t slab_bytes = 4096;

    [[noreturn]] void fail() SLICE_PUSH_NOEXCEPT {
#ifdef SLICE_PUSH_POLICY
        if (!reports_) {
            std::terminate();
        }
#endif
#if defined(SLICE_PUSH_THROWS) || defined(SLICE_PUSH_ABANDON)
        throw std::bad_alloc();
#else
        std::terminate();
#endif
    }

    void push_slab(std::size_t at_least) {
        std::size_t n   = at_least > slab_bytes ? at_least : slab_bytes;
        void*       raw = ::operator new(sizeof(slab) + n);
#ifdef SLICE_COUNT
        ++g_slab_allocs;
#endif
        cur_ = ::new (raw) slab{cur_, static_cast<std::byte*>(raw) + sizeof(slab), n, top_};
        top_ = cur_->base;
    }
    void pop_slab() noexcept {
        slab* s = cur_;
        cur_    = s->prev;
        top_    = s->prev_top;
        ::operator delete(static_cast<void*>(s));
    }

    slab       first_;
    slab*      cur_;
    std::byte* top_;
#ifdef SLICE_PUSH_POLICY
    bool reports_ = false;
#endif
};

// Whether a failed push is a completion: one more signature on the wire of
// every `function`.
#if defined(SLICE_PUSH_THROWS) || defined(SLICE_PUSH_RETURNS)
inline constexpr bool push_can_fail = true;
#else
inline constexpr bool push_can_fail = false;
#endif

// A frame allocator whose failures are reported to whoever pushed. An
// environment offers a strand as `strand*`, or as this (SLICE_PUSH_POLICY).
struct reporting {
    strand* sp;
};

struct get_frame_allocator_t {
    template <class E>
    TH_INLINE auto operator()(const E& e) const noexcept {
        if constexpr (requires { e.query(*this); }) {
            return e.query(*this);
        } else {
            return static_cast<strand*>(nullptr);
        }
    }
};
inline constexpr get_frame_allocator_t get_frame_allocator{};

// Whether the frame allocator an environment offers reports a failed push,
// which is what a `function` asks before deciding what it completes with.
// Without SLICE_PUSH_POLICY there's one answer for the build.
template <class Env>
inline constexpr bool allocator_reports =
#ifdef SLICE_PUSH_POLICY
    std::same_as<decltype(get_frame_allocator(std::declval<const Env&>())), reporting>;
#else
    push_can_fail;
#endif

template <class R>
TH_INLINE strand* frame_allocator_of(const R& r) noexcept {
    auto a = get_frame_allocator(th::get_env(r));
    if constexpr (std::same_as<decltype(a), reporting>) {
        return a.sp;
    } else {
        return a;
    }
}

// either(), for a branch that pushes: where a push can fail, the failure
// passes through to the entry point that reports it. In TAIL mode the
// branches return handles, as either()'s do (no TAIL build lets a push
// throw).
#if TH_MODE == TH_TAIL
template <class F, class G>
TH_TC TH_INLINE no_operation either_pushing(bool first, F f, G g) noexcept {
    TH_TR return either(first, f, g);
}
#else
template <class F, class G>
TH_INLINE auto either_pushing(bool first, F f, G g) SLICE_PUSH_NOEXCEPT
    -> common_handle_t<std::invoke_result_t<F>, std::invoke_result_t<G>> {
    if (first) {
        return f();
    }
    return g();
}
#endif

} // namespace th
