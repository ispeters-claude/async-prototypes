// More bodies for the slice, each hand-lowered as kv.hpp's are, for
// checks_extra.cpp: a leaf that completes from a queue and honours a stop
// request, and three of P4014R2's examples written as direct-style
// functions (the retry loop of 14.2, the backtracker of 14.1, and the
// compound result of 12.10).
#pragma once
#include "fork.hpp"
#include "kv.hpp"

#include <atomic>
#include <thread>

namespace kv {

template <template <class> class Body, class Sigs, class... Args>
TH_INLINE body_sender<Body, Sigs, Args...> extra_body(Args... args) noexcept {
    return {{args...}};
}

// ============================================================================
// A leaf whose answer arrives from a queue: a run_loop someone drains, or a
// thread_pool's. When it runs it asks its receiver's stop token first.
//
//   str fetch(str key) const {
//     co_await schedule(queue_);          // stopped, if stop was requested
//     if (auto* v = lookup(key)) co_return *v;
//     throw not_found{};
//   }
// ============================================================================
class slow5_store final : public kv5_store {
  public:
    explicit slow5_store(task_queue* q) : queue(q) {}
    std::map<str, str>        data;
    task_queue*               queue;
    mutable std::atomic<long> stops_seen{0}, ran{0};
    fetch5_fn                 fetch(str key) const override;
};

template <class R>
struct slow5_op : task {
    [[no_unique_address]] receiver_member_t<R, slow5_op> rcvr;
    const slow5_store*                                   self;
    str*                                                 key;

    slow5_op(R r, const slow5_store* s, str* k) noexcept
        : rcvr(std::move(r)), self(s), key(k) {}
    slow5_op(slow5_op&&) = delete;

    template <class Sig, class... Xs>
    TH_TC TH_INLINE auto finish(Xs&&... xs) noexcept {
        if constexpr (has_payload<Sig>) {
            construct_payload<Sig>(destination_of<R, Sig>(rcvr), std::forward<Xs>(xs)...);
        }
        TH_TR return later<Sig>(rcvr);
    }
#if TH_MODE == TH_TAIL
    TH_TC static erased_result execute(void* p) noexcept {
        auto& o = *static_cast<slow5_op*>(p);
        ++o.self->ran;
        if (get_stop_token(th::get_env(o.rcvr)).stop_requested()) {
            ++o.self->stops_seen;
            TH_TR return o.template finish<set_stopped_t()>();
        }
        auto it = o.self->data.find(*o.key);
        if (it != o.self->data.end()) {
            ::new (destination_of<R, set_value_t(str)>(o.rcvr)) str(it->second);
            TH_TR return later<set_value_t(str)>(o.rcvr);
        }
        ::new (destination_of<R, set_error_t(not_found)>(o.rcvr)) not_found{};
        TH_TR return later<set_error_t(not_found)>(o.rcvr);
    }
    TH_TC TH_INLINE static no_operation
    submit(R rcvr, const slow5_store* s, str* k) noexcept {
        void* p = frame_allocator_of(rcvr)->push(sizeof(slow5_op), alignof(slow5_op));
        auto* o = ::new (p) slow5_op(std::move(rcvr), s, k);
        o->work = erased_handle(&execute, static_cast<void*>(o));
        s->queue->push(o);
        return {};
    }
#else
    static erased_handle execute(void* p) noexcept {
        auto& o = *static_cast<slow5_op*>(p);
        ++o.self->ran;
        if (get_stop_token(th::get_env(o.rcvr)).stop_requested()) {
            ++o.self->stops_seen;
            return settle(o.template finish<set_stopped_t()>());
        }
        auto it = o.self->data.find(*o.key);
        return settle(either(
            it != o.self->data.end(),
            [&] { return o.template finish<set_value_t(str)>(it->second); },
            [&] { return o.template finish<set_error_t(not_found)>(not_found{}); }));
    }
    // It always waits, so it always pushes itself.
    TH_INLINE static auto
    submit(R rcvr, const slow5_store* s, str* k) SLICE_PUSH_NOEXCEPT {
        SLICE_WITH_FRAME(rcvr, slow5_op, p, {
            auto* o = ::new (p) slow5_op(std::move(rcvr), s, k);
            o->work = erased_handle(&execute, static_cast<void*>(o));
            s->queue->push(o);
            return no_operation{};
        });
    }
#endif
};
inline fetch5_fn slow5_store::fetch(str key) const {
    return fetch5_fn(
        *this, std::move(key), [](const slow5_store& self, str& key) noexcept {
            return extra_body<slow5_op, fetch5_sigs>(&self, &key);
        });
}

// ============================================================================
// P4014R2 14.2, the retry algorithm, as its "equivalent program":
//
//   str fetch(str key) const {
//     for (;;) {
//       try { co_return co_await inner_->fetch(key); }
//       catch (...) { ++retries_; }
//     }
//   }
//
// Every error is caught and the call made again; a value, or stopped, passes
// through to the caller. Each attempt's frames are released before the next
// is started, so the loop's storage doesn't grow.
// ============================================================================
class retry_store final : public kv5_store {
  public:
    explicit retry_store(const kv5_store* i) : inner(i) {}
    const kv5_store* inner;
    mutable long     retries = 0;
    fetch5_fn        fetch(str key) const override;
};

template <class R>
struct retry_op {
    static constexpr bool dead_at_completion = true;
    using ar                                 = await_rcvr<retry_op, 0>;

    [[no_unique_address]] receiver_member_t<R, retry_op> rcvr;
    const retry_store*                                   self;
    str*                                                 key;
    // The handler's error, whichever it is: none of them needs destroying.
    alignas(std::max_align_t) std::byte caught[16];
    await_slot<fetch5_fn, ar> call;
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }

    retry_op(R r, const retry_store* s, str* k) noexcept
        : rcvr(std::move(r)), self(s), key(k) {}
    retry_op(retry_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return self->inner->fetch(str(*key)); }, ar(this));
    }
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (same_as<tag_of_t<Sig>, set_error_t>) {
            static_assert(sizeof(payload_t<Sig>) <= sizeof caught &&
                          std::is_trivially_destructible_v<payload_t<Sig>>);
            return caught;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        if constexpr (same_as<tag_of_t<Sig>, set_error_t>) {
            ++self->retries;
            TH_TR return call.start_later([&] { return self->inner->fetch(str(*key)); },
                                          ar(this));
        } else {
            TH_TR return later<Sig>(rcvr);
        }
    }
};
inline fetch5_fn retry_store::fetch(str key) const {
    return fetch5_fn(
        *this, std::move(key), [](const retry_store& self, str& key) noexcept {
            return extra_body<retry_op, fetch5_sigs>(&self, &key);
        });
}

// A store that fails a number of times before it answers.
class flaky5_store final : public kv5_store {
  public:
    explicit flaky5_store(const kv5_store* i) : inner(i) {}
    const kv5_store* inner;
    mutable int      failures_left = 0;
    fetch5_fn        fetch(str key) const override;
};
template <class R>
struct flaky5_op {
    static constexpr bool dead_at_completion = true;
    using ar                                 = await_rcvr<flaky5_op, 0>;
    [[no_unique_address]] receiver_member_t<R, flaky5_op> rcvr;
    const flaky5_store*                                   self;
    str*                                                  key;
    await_slot<fetch5_fn, ar>                             call;
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }
    flaky5_op(R r, const flaky5_store* s, str* k) noexcept
        : rcvr(std::move(r)), self(s), key(k) {}
    flaky5_op(flaky5_op&&) = delete;

    // if (failures_left_ > 0) { --failures_left_; throw timed_out{1}; }
    // co_return co_await inner_->fetch(std::move(key));
#if TH_MODE == TH_TAIL
    TH_TC TH_INLINE static no_operation
    submit(R rcvr, const flaky5_store* s, str* k) noexcept {
        if (s->failures_left > 0) {
            --s->failures_left;
            ::new (destination_of<R, set_error_t(timed_out)>(rcvr)) timed_out{1};
            TH_TR return later_from<set_error_t(timed_out)>(std::move(rcvr));
        }
        void* p = frame_allocator_of(rcvr)->push(sizeof(flaky5_op), alignof(flaky5_op));
        auto* b = ::new (p) flaky5_op(std::move(rcvr), s, k);
        // b by value: this frame is gone when the call runs.
        TH_TR return b->call.start(
            [b] { return b->self->inner->fetch(std::move(*b->key)); }, ar(b));
    }
#else
    TH_INLINE static auto
    submit(R rcvr, const flaky5_store* s, str* k) SLICE_PUSH_NOEXCEPT {
        return either_pushing(
            s->failures_left > 0,
            [&] {
                --s->failures_left;
                ::new (destination_of<R, set_error_t(timed_out)>(rcvr)) timed_out{1};
                return later<set_error_t(timed_out)>(rcvr);
            },
            [&] {
                SLICE_WITH_FRAME(rcvr, flaky5_op, p, {
                    auto* b = ::new (p) flaky5_op(std::move(rcvr), s, k);
                    return b->call.start(
                        [&] { return b->self->inner->fetch(std::move(*b->key)); }, ar(b));
                });
            });
    }
#endif
    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return self->inner->fetch(std::move(*key)); },
                                ar(this));
    }
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        return destination_of<R, Sig>(rcvr);
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        TH_TR return later<Sig>(rcvr);
    }
};
inline fetch5_fn flaky5_store::fetch(str key) const {
    return fetch5_fn(
        *this, std::move(key), [](const flaky5_store& self, str& key) noexcept {
            return extra_body<flaky5_op, fetch5_sigs>(&self, &key);
        });
}

// ============================================================================
// P4014R2 14.1, the backtracker, as its "equivalent program": a function
// that calls itself.
//
//   const node* search(const node* n) const {
//     ++visits_;
//     if (n == nullptr) co_return nullptr;
//     if (n->value == target_) co_return n;
//     if (auto* found = co_await search(n->left)) co_return found;
//     co_return co_await search(n->right);
//   }
//
// The sender version needs a type-erased sender per level, which C++26
// doesn't have and which allocates. Here the recursion is a `function`
// awaiting the same `function`, and each level's frame is on the async
// stack while that level waits.
// ============================================================================
struct node {
    int         value;
    const node* left;
    const node* right;
};
using find_sigs = completion_signatures<set_value_t(const node*)>;
using find_fn   = function<find_sigs, const node*>;

class tree_search {
  public:
    explicit tree_search(int t) : target(t) {}
    int          target;
    mutable long visits = 0;
    find_fn      search(const node* n) const;
};

template <class R>
struct search_op {
    static constexpr bool dead_at_completion = true;
    using vsig                               = set_value_t(const node*);
    using a1                                 = await_rcvr<search_op, 0>;
    using a2                                 = await_rcvr<search_op, 1>;

    [[no_unique_address]] receiver_member_t<R, search_op> rcvr;
    const tree_search*                                    self;
    const node*                                           n;
    const node** found = nullptr; // the returned local, at the caller's destination
    await_slot<find_fn, a1> left;
    await_slot<find_fn, a2> right;
    template <int Which>
    TH_INLINE auto& awaited() noexcept {
        if constexpr (Which == 0) {
            return left;
        } else {
            return right;
        }
    }

    search_op(R r, const tree_search* s, const node* at) noexcept
        : rcvr(std::move(r)), self(s), n(at) {}
    search_op(search_op&&) = delete;

    // A null node and a match answer without waiting, and push nothing.
#if TH_MODE == TH_TAIL
    TH_TC TH_INLINE static no_operation
    submit(R rcvr, const tree_search* s, const node** at) noexcept {
        ++s->visits;
        const node* here = *at;
        if (here == nullptr || here->value == s->target) {
            ::new (destination_of<R, vsig>(rcvr)) const node*(here);
            TH_TR return later_from<vsig>(std::move(rcvr));
        }
        void* p = frame_allocator_of(rcvr)->push(sizeof(search_op), alignof(search_op));
        auto* b = ::new (p) search_op(std::move(rcvr), s, here);
        TH_TR return b->descend();
    }
#else
    TH_INLINE static auto
    submit(R rcvr, const tree_search* s, const node** at) SLICE_PUSH_NOEXCEPT {
        ++s->visits;
        const node* here = *at;
        return either_pushing(
            here == nullptr || here->value == s->target,
            [&] {
                ::new (destination_of<R, vsig>(rcvr)) const node*(here);
                return later<vsig>(rcvr);
            },
            [&] {
                SLICE_WITH_FRAME(rcvr, search_op, p, {
                    auto* b = ::new (p) search_op(std::move(rcvr), s, here);
                    return b->descend();
                });
            });
    }
#endif
    TH_TC TH_INLINE auto start() & noexcept { TH_TR return descend(); }
    TH_TC TH_INLINE auto descend() noexcept {
        found = static_cast<const node**>(destination_of<R, vsig>(rcvr));
        TH_TR return left.start([&] { return self->search(n->left); }, a1(this));
    }
    template <int W, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (W == 0 && same_as<Sig, vsig>) {
            return found;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int W, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        if constexpr (W == 0 && same_as<Sig, vsig>) {
            left.reset();
#if TH_MODE == TH_TAIL
            if (*found != nullptr) {
                TH_TR return later<vsig>(rcvr);
            }
            TH_TR return right.start_later([this] { return self->search(n->right); },
                                           a2(this));
#else
            return either(
                *found != nullptr,
                [&] { return later<vsig>(rcvr); },
                [&] {
                    return right.start_later([&] { return self->search(n->right); },
                                             a2(this));
                });
#endif
        } else if constexpr (W == 0) {
            left.reset();
            TH_TR return later<Sig>(rcvr);
        } else {
            right.reset();
            TH_TR return later<Sig>(rcvr);
        }
    }
};
inline find_fn tree_search::search(const node* n) const {
    return find_fn(
        *this, std::move(n), [](const tree_search& self, const node*& n) noexcept {
            return extra_body<search_op, find_sigs>(&self, &n);
        });
}

// ============================================================================
// P4014R2 12.10, a compound result: a completion with two values, which the
// caller names with a structured binding.
//
//   (error, count) read(int fd) const;      // set_value(int, std::size_t)
//   std::size_t read_or_zero(int fd) const {
//     auto [ec, n] = co_await read(fd);
//     if (ec == 0) co_return n;
//     co_return 0;
//   }
// ============================================================================
using read_sigs  = completion_signatures<set_value_t(int, std::size_t)>;
using read_fn    = function<read_sigs, int>;
using count_sigs = completion_signatures<set_value_t(std::size_t)>;
using count_fn   = function<count_sigs, int>;

class reader {
  public:
    read_fn  read(int fd) const;
    count_fn read_or_zero(int fd) const;
};

template <class R>
struct read_op {
    static constexpr bool                               completes_inline = true;
    [[no_unique_address]] receiver_member_t<R, read_op> rcvr;
    int*                                                fd;
    read_op(R r, const reader*, int* f) noexcept : rcvr(std::move(r)), fd(f) {}
    read_op(read_op&&) = delete;
#if TH_MODE == TH_TAIL
    TH_TC TH_INLINE static no_operation
    start_parts(R rcvr, const reader*, int* fd) noexcept {
        using sig = set_value_t(int, std::size_t);
        construct_payload<sig>(destination_of<R, sig>(rcvr),
                               *fd == 3 ? 0 : 104,
                               *fd == 3 ? std::size_t(100) : std::size_t(7));
        TH_TR return later_from<sig>(std::move(rcvr));
    }
#endif
    TH_INLINE auto start() & noexcept {
        using sig = set_value_t(int, std::size_t);
        // fd 3 reads 100 bytes; any other fails with error 104 after 7.
        construct_payload<sig>(destination_of<R, sig>(rcvr),
                               *fd == 3 ? 0 : 104,
                               *fd == 3 ? std::size_t(100) : std::size_t(7));
        return later<sig>(rcvr);
    }
};
template <class R>
struct read_or_zero_op {
    static constexpr bool dead_at_completion = true;
    using in                                 = set_value_t(int, std::size_t);
    using out                                = set_value_t(std::size_t);
    using ar                                 = await_rcvr<read_or_zero_op, 0>;

    [[no_unique_address]] receiver_member_t<R, read_or_zero_op> rcvr;
    const reader*                                               self;
    int*                                                        fd;
    uninit<payload_t<in>>                                       got; // [ec, n]
    await_slot<read_fn, ar>                                     call;
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }
    read_or_zero_op(R r, const reader* s, int* f) noexcept
        : rcvr(std::move(r)), self(s), fd(f) {}
    read_or_zero_op(read_or_zero_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return self->read(*fd); }, ar(this));
    }
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (same_as<Sig, in>) {
            return &got.value;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        if constexpr (same_as<Sig, in>) {
            int         ec = got.value.template get<0>();
            std::size_t n  = got.value.template get<1>();
            std::destroy_at(&got.value);
            ::new (destination_of<R, out>(rcvr)) std::size_t(ec == 0 ? n : 0);
            TH_TR return later<out>(rcvr);
        } else {
            TH_TR return later<Sig>(rcvr);
        }
    }
};
inline read_fn reader::read(int fd) const {
    return read_fn(*this, std::move(fd), [](const reader& self, int& fd) noexcept {
        return extra_body<read_op, read_sigs>(&self, &fd);
    });
}
inline count_fn reader::read_or_zero(int fd) const {
    return count_fn(*this, std::move(fd), [](const reader& self, int& fd) noexcept {
        return extra_body<read_or_zero_op, count_sigs>(&self, &fd);
    });
}

} // namespace kv
