// C++ senders over the C gate and leaf (c_gate.h), through the C binding
// (th_c.h). DEFER only.
//
//   c_locked(gate, child)  serial_gate's locked, with the gate in C: its
//                          release is a deferring step that calls
//                          c_gate_release, which decides in C whether to
//                          defer R (through th_push_back) and run W
//   c_leaf{v}              a leaf whose start is C: the operation hands C its
//                          receiver's erased completion and destination, and
//                          its start is the C function, as an erased handle
//
// Crossing into C erases: R is an erased handle even where the release is
// uncontended, and C runs the push out of line.
//
// A C function called through erased_handle's fn_t (and a C++ thunk called
// through th_handle_fn) is a call through an incompatible function type:
// undefined in C++, caught by Clang's -fsanitize=function, and it would trap
// under kCFI. The layouts match (th_c.cpp checks), so it works on the ABIs
// measured, but a sound binding needs the protocol's erased function type
// to be one C can declare: the C++ handle and deferrer types would have to be
// the C types.
#pragma once
#include "algos.hpp"
#include "c_gate.h"

#if TH_MODE != TH_DEFER
    #error "the C binding is the deferral protocol's: DEFER only"
#endif

namespace th {

// Between the two function types (see above), through void(*)() so that
// -Wcast-function-type accepts it as deliberate.
template <class To, class From>
TH_RUNTIME_INLINE To fn_cast(From f) noexcept {
    return reinterpret_cast<To>(reinterpret_cast<void (*)()>(f));
}
TH_RUNTIME_INLINE th_handle to_c(erased_handle e) noexcept {
    return {fn_cast<th_handle_fn>(e.fn()), e.data()};
}
TH_RUNTIME_INLINE erased_handle from_c(th_handle h) noexcept {
    return {fn_cast<erased_handle::fn_t>(h.fn), h.data};
}
TH_RUNTIME_INLINE th_deferrer* to_c(deferrer& d) noexcept {
    return reinterpret_cast<th_deferrer*>(&d);
}

struct c_gate_ref {
    c_gate g;
    c_gate_ref() noexcept { c_gate_init(&g); }
    c_gate_ref(c_gate_ref&&) = delete;
    bool idle() noexcept { return c_gate_idle(&g); }
};

template <class Child, class R>
struct c_locked_op {
    struct rcvr_t : operation_handle<rcvr_t, c_locked_op> {
        using base_t = operation_handle<rcvr_t, c_locked_op>;
        using base_t::base_t;

      private:
        friend base_t;
        template <class Sig>
        constexpr static void* destination_for(c_locked_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_of_t<R> env_for(c_locked_op& self) noexcept {
            return th::get_env(self.rcvr);
        }
        template <class Sig>
        TH_INLINE static auto resume(c_locked_op& self) noexcept {
            self.release_.r = erased_handle(later<Sig>(self.rcvr));
            return deferring_handle<release_step>(&self.release_);
        }
    };

    // The release, in C.
    struct release_step {
        c_locked_op*  op;
        erased_handle r;
        TH_RUNTIME_INLINE erased_handle defer(deferrer& d) noexcept {
            return from_c(c_gate_release(&op->gate->g, to_c(d), &op->node, to_c(r)));
        }
    };

    c_gate_ref*                                        gate;
    [[no_unique_address]] receiver_member_t<R, c_locked_op> rcvr;
    connect_result_t<Child, rcvr_t>                    child;
    c_gate_waiter                                      waiting{};
    th_deferral                                        node{};
    release_step                                       release_{this, {}};

    c_locked_op(c_gate_ref* g, Child&& c, R r)
        : gate(g), rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t{this})) {}
    c_locked_op(c_locked_op&&) = delete;

    TH_INLINE auto start() & noexcept {
        waiting.admit =
            to_c(erased_handle(operation_handle<connect_result_t<Child, rcvr_t>>(&child)));
        return either(
            c_gate_acquire(&gate->g, &waiting),
            [this] { return th::start(child); },
            [] { return no_operation{}; });
    }
};

template <class Child>
struct c_locked_sender {
    c_gate_ref* gate;
    Child       child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, Env>();
    }
    template <class R>
    c_locked_op<Child, R> connect(R rcvr) && {
        return {gate, std::move(child), std::move(rcvr)};
    }
};
template <class Child>
c_locked_sender<std::decay_t<Child>> c_locked(c_gate_ref& g, Child&& c) {
    return {&g, std::forward<Child>(c)};
}

struct c_leaf {
    int v;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int)>();
    }
    template <class R>
    struct op {
        R         rcvr;
        c_leaf_op cop;

        TH_INLINE erased_handle start() & noexcept {
            cop.dest = static_cast<int*>(destination_of<R, set_value_t(int)>(rcvr));
            cop.complete = to_c(erased_handle(rcvr.template complete<set_value_t(int)>()));
            return {fn_cast<erased_handle::fn_t>(&c_leaf_start), &cop};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), {{nullptr, nullptr}, nullptr, v}};
    }
};

} // namespace th
