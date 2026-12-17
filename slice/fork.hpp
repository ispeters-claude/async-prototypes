// A fork's own async stack.
//
//   own_strand<Bytes>(child)
//
// completes as child does, and gives child a strand of its own: Bytes of
// first slab inside this operation, offered to child as its frame allocator.
// Frames on one strand are released in the order opposite to that in which
// they were pushed, which holds along one sequential path and not between
// the children of a when_all, whose calls overlap. So each child that makes
// a call gets its own strand, and the strands' first slabs are in the
// when_all's operation: on the parent's strand if that's where the parent's
// frame is, and released with it when every child has completed (the first
// of the two tiers of W-141; a child that outgrows its slab takes more from
// operator new).
//
// The rest of the environment passes through, so a stop request reaches the
// child as before. With SLICE_PUSH_POLICY the child's strand takes the
// default policy.
#pragma once
#include "function.hpp"

#include <cassert>
#include <cstddef>

namespace th {

template <class Child, class R, std::size_t Bytes>
struct own_strand_op {
    using alloc_prop = prop<get_frame_allocator_t, strand*>;

    struct rcvr_t : operation_handle<rcvr_t, own_strand_op> {
        using base_t = operation_handle<rcvr_t, own_strand_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in own_strand_op.
        template <class C>
        TH_RUNTIME_INLINE static own_strand_op* parent_of(C* c) noexcept {
            return container_of<own_strand_op>(
                c, [](own_strand_op* p) { return &p->child; });
        }

        template <class Sig>
        TH_INLINE static void* destination_for(own_strand_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env<alloc_prop, env_of_t<R>>
        env_for(own_strand_op& self) noexcept {
            return {alloc_prop{&self.sp}, th::get_env(self.rcvr)};
        }
        template <class Sig>
        TH_INLINE static auto resume(own_strand_op& self TH_AND_DRIVER) noexcept {
            assert(self.sp.empty() && "a fork completed with frames on its strand");
            return later<Sig>(self.rcvr TH_AND_PASS);
        }
    };

    [[no_unique_address]] receiver_member_t<R, own_strand_op> rcvr;
    alignas(std::max_align_t) std::byte slab[Bytes];
    strand                          sp{slab, Bytes};
    connect_result_t<Child, rcvr_t> child;

    own_strand_op(Child&& c, R r)
        : rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t(this))) {}
    own_strand_op(own_strand_op&&) = delete;

    TH_INLINE auto start(TH_DRIVER) & noexcept { return th::start(child TH_AND_PASS); }
};

template <class Child, std::size_t Bytes>
struct own_strand_sender {
    Child child;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, env<prop<get_frame_allocator_t, strand*>, Env>>();
    }
    template <class R>
    own_strand_op<Child, R, Bytes> connect(R rcvr) && {
        return {std::move(child), std::move(rcvr)};
    }
};
template <std::size_t Bytes = 512, class Child>
own_strand_sender<std::decay_t<Child>, Bytes> own_strand(Child&& c) {
    return {std::forward<Child>(c)};
}

} // namespace th
