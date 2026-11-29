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
//   by default        push is noexcept, and a failure ends the program
//   SLICE_PUSH_THROWS push throws std::bad_alloc, and `function` reports it
//                     to the caller as set_error(std::exception_ptr)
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

#ifdef SLICE_PUSH_THROWS
    #define SLICE_PUSH_NOEXCEPT
#else
    #define SLICE_PUSH_NOEXCEPT noexcept
#endif

#ifdef SLICE_COUNT
// Heap allocations made by slabs, and the high-water mark of frame storage.
inline long        g_slab_allocs = 0;
inline std::size_t g_frame_bytes = 0, g_frame_high = 0;
// The checks' fault injection: the push with this number fails, counting
// from 1 since g_pushes was last zeroed. Only the counting builds have it,
// so the bench's push is the plain one.
inline long g_pushes = 0, g_fail_push_at = 0;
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

    // Storage for a frame of `size` bytes aligned to `align`.
    void* push(std::size_t size, std::size_t align) SLICE_PUSH_NOEXCEPT {
#ifdef SLICE_COUNT
        if (++g_pushes == g_fail_push_at) {
            fail();
        }
#endif
        auto*       at   = align_up(top_, align);
        std::size_t used = std::size_t(at - cur_->base) + size;
        if (used > cur_->size) [[unlikely]] {
            if (first_.prev_top != nullptr) {
                fail();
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

    [[noreturn]] static void fail() SLICE_PUSH_NOEXCEPT {
#ifdef SLICE_PUSH_THROWS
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
};

// Whether a push can report failure, which is what a `function` asks its
// frame allocator before deciding what it completes with.
inline constexpr bool push_can_fail = !noexcept(std::declval<strand&>().push(1, 1));

struct get_frame_allocator_t {
    template <class E>
    TH_INLINE strand* operator()(const E& e) const noexcept {
        if constexpr (requires { e.query(*this); }) {
            return e.query(*this);
        } else {
            return nullptr;
        }
    }
};
inline constexpr get_frame_allocator_t get_frame_allocator{};

template <class R>
TH_INLINE strand* frame_allocator_of(const R& r) noexcept {
    return get_frame_allocator(th::get_env(r));
}

// either(), for a branch that pushes: where a push can fail, the failure
// passes through to the entry point that reports it.
template <class F, class G>
TH_INLINE auto either_pushing(bool first, F f, G g) SLICE_PUSH_NOEXCEPT
    -> common_handle_t<std::invoke_result_t<F>, std::invoke_result_t<G>> {
    if (first) {
        return f();
    }
    return g();
}

} // namespace th
