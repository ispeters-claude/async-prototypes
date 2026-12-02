// The slice's bodies: kv_store's spine, each function hand-lowered as a
// compiler would lower its direct-style body, behind the stand-in
// `function`. The direct-style source of each is in its comment.
//
// Lowering rules, the same everywhere (D4471's, as settled):
// - An awaited call's `function` is a temporary that lives to the end of the
//   full-expression; its operation state is destroyed when it completes,
//   before the body carries on.
// - A local that is returned (`auto v = co_await f(); ... co_return v;`) is
//   constructed at the caller's destination, and its address is asked for
//   once, when it comes into existence.
// - `co_return co_await f(...)` passes the callee's completions through: the
//   callee is told the caller's destinations.
// - A `catch` handler for a typed error gives that error storage of the
//   frame's own: the callee's error is filtered there.
// - Parameters are the callee's: a body may move from them. They live in the
//   caller's `function` (the factory borrows them).
// - A body runs on the machine stack until it has to wait, and only then
//   pushes a frame on the strand: itself, holding what survives the wait.
//   A body that completes first pushes nothing.
#pragma once
#include "function.hpp"
#include "sched.hpp"

#include <map>
#include <optional>
#include <string>

// ---- an instrumented string, to count copies and moves --------------------
#ifdef SLICE_COUNT
struct str {
    std::string s;
    // counted separately for keys ("k...") and values (everything else)
    inline static long key_copies, key_moves, val_copies, val_moves;
    static bool        is_key(const str& o) { return !o.s.empty() && o.s[0] == 'k'; }
    str() = default;
    str(const char* p) : s(p) {}
    str(const str& o) : s(o.s) { ++(is_key(o) ? key_copies : val_copies); }
    str(str&& o) noexcept : s(std::move(o.s)) { ++(is_key(*this) ? key_moves : val_moves); }
    str& operator=(const str& o) {
        ++(is_key(o) ? key_copies : val_copies);
        s = o.s;
        return *this;
    }
    str& operator=(str&& o) noexcept {
        s = std::move(o.s);
        ++(is_key(*this) ? key_moves : val_moves);
        return *this;
    }
    friend bool operator<(const str& a, const str& b) { return a.s < b.s; }
    friend bool operator==(const str& a, const str& b) { return a.s == b.s; }
    static void reset() { key_copies = key_moves = val_copies = val_moves = 0; }
};
#else
using str = std::string;
#endif

namespace kv {

using namespace th;

// ---- what the functions complete with -----------------------------------
struct not_found {};
struct timed_out {
    int after_ms;
};
struct corrupt {
    int code;
};
// A value that can't be moved: it must be constructed where it ends up.
struct pinned {
    int v;
    explicit pinned(int x) noexcept : v(x) {}
    pinned(pinned&&) = delete;
};

using value_t = std::optional<str>;

// SLICE_OVERFLOW_SLOT adds a completion to the spine's functions that
// nothing sends: what a slot for a failed frame allocation would cost a
// call that doesn't fail.
struct overflow {};
#ifdef SLICE_OVERFLOW_SLOT
    #define KV_OVERFLOW , set_error_t(overflow)
#else
    #define KV_OVERFLOW
#endif
using get_sigs    = completion_signatures<set_value_t(value_t) KV_OVERFLOW>;
using fetch_sigs  = completion_signatures<set_value_t(str), set_error_t(not_found) KV_OVERFLOW>;
using fetch5_sigs = completion_signatures<set_value_t(str),
                                          set_error_t(not_found),
                                          set_error_t(timed_out),
                                          set_error_t(corrupt),
                                          set_stopped_t()>;
using str_sigs    = completion_signatures<set_value_t(str) KV_OVERFLOW>;
using pinned_sigs = completion_signatures<set_value_t(pinned), set_error_t(not_found)>;
using pinned_value_sigs = completion_signatures<set_value_t(pinned)>;

// SLICE_DIRECT_ENTRY (W-150): an interface function's virtual function is its
// entry point, name_submit(args, k, sp), and name(args...) is an inline
// function that only gathers the arguments. Otherwise the virtual function
// returns a `function`, whose descriptor has the entry point.
#define KV_STRIP(...) __VA_ARGS__
#ifdef SLICE_DIRECT_ENTRY
    #define KV_TAG(tag, Iface, name)                                                \
        struct Iface;                                                               \
        struct tag {                                                                \
            using iface = Iface;                                                    \
            template <class I, class A, class K> /* I is Iface, complete by then */ \
            TH_TC TH_INLINE static erased_result                                    \
            call(const I* o, A* a, K* k SLICE_OUT_PARAM, strand* sp) noexcept {     \
                TH_TR return o->name##_submit(a, k SLICE_OUT_ARG, sp);              \
            }                                                                       \
        }
KV_TAG(get_tag, kv_store, get);
KV_TAG(fetch_tag, kv_store, fetch);
KV_TAG(fetch5_tag, kv5_store, fetch);
KV_TAG(get_or_tag, defaulting, get_or);
KV_TAG(pinned_tag, pinned_store, fetch);
KV_TAG(pinned_value_tag, pinned_defaulting, get_or);
using get_fn          = direct_function<get_sigs, get_tag, str>;
using fetch_fn        = direct_function<fetch_sigs, fetch_tag, str>;
using fetch5_fn       = direct_function<fetch5_sigs, fetch5_tag, str>;
using get_or_fn       = direct_function<str_sigs, get_or_tag, str, str>;
using pinned_fn       = direct_function<pinned_sigs, pinned_tag, str>;
using pinned_value_fn = direct_function<pinned_value_sigs, pinned_value_tag, str>;
    #define KV_ENTRY_DECL(name, Fn)                                      \
        erased_result name##_submit(Fn::args_t*         args,            \
                                    fn_record<Fn::n>* k SLICE_OUT_PARAM, \
                                    strand*             sp) const noexcept
    #define KV_IFACE(name, Fn, params, fwd)        \
        TH_TC virtual KV_ENTRY_DECL(name, Fn) = 0; \
        TH_INLINE Fn name(KV_STRIP params) const { return Fn(this, KV_STRIP fwd); }
    #define KV_OVERRIDE(name, Fn, params) TH_TC KV_ENTRY_DECL(name, Fn) override
#else
using get_fn          = function<get_sigs, str>;
using fetch_fn        = function<fetch_sigs, str>;
using fetch5_fn       = function<fetch5_sigs, str>;
using get_or_fn       = function<str_sigs, str, str>;
using pinned_fn       = function<pinned_sigs, str>;
using pinned_value_fn = function<pinned_value_sigs, str>;
    #define KV_IFACE(name, Fn, params, fwd) virtual Fn name(KV_STRIP params) const = 0;
    #define KV_OVERRIDE(name, Fn, params) Fn name(KV_STRIP params) const override
#endif

// ---- the interfaces ---------------------------------------------------------
// SLICE_ARGS_BY_REF: an interface's parameters are rvalue references, so the
// `function` an implementation returns is the first object the argument is
// moved into. It stands in for arguments in place, a `function` whose curried
// arguments are initialized by the call's own argument expressions: a by-value
// parameter costs a move into the parameter and another into the `function`.
#ifdef SLICE_ARGS_BY_REF
    #define KV_PARAM(T) T&&
#else
    #define KV_PARAM(T) T
#endif
struct kv_store {
    KV_IFACE(get, get_fn, (KV_PARAM(str) key), (std::move(key)))
    KV_IFACE(fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)))
    virtual ~kv_store()                   = default;
};
struct kv5_store {
    KV_IFACE(fetch, fetch5_fn, (KV_PARAM(str) key), (std::move(key)))
    virtual ~kv5_store()                   = default;
};
struct defaulting {
    KV_IFACE(get_or, get_or_fn, (KV_PARAM(str) key, KV_PARAM(str) fallback), (std::move(key), std::move(fallback)))
    virtual ~defaulting()                                 = default;
};
struct pinned_store {
    KV_IFACE(fetch, pinned_fn, (KV_PARAM(str) key), (std::move(key)))
    virtual ~pinned_store()                = default;
};
struct pinned_defaulting {
    KV_IFACE(get_or, pinned_value_fn, (KV_PARAM(str) key), (std::move(key)))
    virtual ~pinned_defaulting()                  = default;
};

// ---- deferred work, standing in for an event loop -----------------------
// One thread; no lock. Whoever drains it is the bottom of the machine stack.
struct local_queue {
    task*  head = nullptr;
    task** tail = &head;
    void   push(task* t) noexcept {
        t->next = nullptr;
        *tail   = t;
        tail    = &t->next;
    }
    void drain() noexcept {
        while (task* t = head) {
            head = t->next;
            if (!head) {
                tail = &head;
            }
            erased_handle work = t->work;
            th::run(work);
        }
    }
};
inline local_queue g_loop;

// ---- an awaited call ---------------------------------------------------------
// The temporary `function` and the operation connected to it. Both end when
// the call completes (reset()), before the body carries on.
//
// SLICE_NO_LIVE_FLAGS: a slot<T> records whether it holds a T, and tests that
// when it's filled, reset and destroyed. A lowered body needs no such record:
// it knows which of its awaited calls is alive as it knows its suspension
// point, and each on<>() resets exactly the call that completed. With the
// switch an awaited call's storage is bare.
template <class T>
class bare_slot {
  public:
    bare_slot() noexcept {}
    ~bare_slot() {}
    bare_slot(bare_slot&&) = delete;
    T& operator*() noexcept { return value_; }
    template <class F>
    TH_INLINE T& emplace_from(F f) {
        return *::new (&value_) T(f());
    }
    TH_INLINE void reset() noexcept { value_.~T(); }

  private:
    union {
        T value_;
    };
};
#ifdef SLICE_NO_LIVE_FLAGS
template <class T>
using await_storage = bare_slot<T>;
#else
template <class T>
using await_storage = slot<T>;
#endif

template <class Fn, class Rcvr>
struct await_slot {
    await_storage<Fn>                          call;
    await_storage<connect_result_t<Fn&, Rcvr>> op;

    template <class Make>
    TH_INLINE auto& connect(Make make, Rcvr r) SLICE_CONNECT_NOEXCEPT {
        call.emplace_from(make);
        return op.emplace_from([&] { return th::connect(*call, std::move(r)); });
    }
#if defined(SLICE_ALLOC_CONNECT) && SLICE_ALLOC_CONNECT == 1
    // Where connect allocates and throws, a body is in let_value's position:
    // it connects its callee while it runs, so it catches what that connect
    // throws and completes with it, through the completion it would have
    // got from the callee.
    template <class Make>
    erased_handle start(Make make, Rcvr r) noexcept {
        Rcvr mine(r);
        try {
            return settle(th::start(connect(make, std::move(r))));
        } catch (...) {
            ::new (mine.template destination<push_failure_sig>())
                std::exception_ptr(std::current_exception());
            return settle(mine.template complete<push_failure_sig>());
        }
    }
    template <class Make>
    erased_handle start_later(Make make, Rcvr r) noexcept {
        Rcvr mine(r);
        try {
            return settle(th::start_later(connect(make, std::move(r))));
        } catch (...) {
            ::new (mine.template destination<push_failure_sig>())
                std::exception_ptr(std::current_exception());
            return settle(mine.template complete<push_failure_sig>());
        }
    }
#elif TH_MODE == TH_TAIL
    // Connecting may throw (make isn't noexcept), so it comes before the tail
    // call. In a branch of either(), pick_start_later connects and returns
    // the handle that starts.
    template <class Make>
    TH_TC TH_INLINE no_operation start(Make make, Rcvr r) noexcept {
        auto& o = connect(make, std::move(r));
        TH_TR return th::start(o);
    }
    template <class Make>
    TH_TC TH_INLINE no_operation start_later(Make make, Rcvr r) noexcept {
        auto& o = connect(make, std::move(r));
        TH_TR return th::start_later(o);
    }
    template <class Make>
    TH_INLINE auto pick_start_later(Make make, Rcvr r) noexcept {
        return th::pick_start_later(connect(make, std::move(r)));
    }
#else
    // At the start of a body: the call is the body's first transfer of
    // control, so starting it is a plain call.
    template <class Make>
    TH_INLINE auto start(Make make, Rcvr r) noexcept {
        return th::start(connect(make, std::move(r)));
    }
    // From inside a completion: deferred, as let_value starts its second.
    template <class Make>
    TH_INLINE auto start_later(Make make, Rcvr r) noexcept {
        return th::start_later(connect(make, std::move(r)));
    }
    template <class Make>
    TH_INLINE auto pick_start_later(Make make, Rcvr r) noexcept {
        return start_later(make, std::move(r));
    }
#endif
    TH_INLINE void reset() noexcept {
        op.reset();
        call.reset();
    }
};

// A receiver for an awaited call inside the operation Op: destinations and
// completions are Op's business (Op::dest<Which, Sig>, Op::on<Which, Sig>), and
// so is where the call is (Op::awaited<Which>()).
template <class Op, int Which>
struct await_rcvr : operation_handle<await_rcvr<Op, Which>, Op> {
    using base_t = operation_handle<await_rcvr, Op>;
    using base_t::base_t;

  private:
    friend base_t;

    // Inlinable: the child is at a fixed place in Op.
    template <class C>
    TH_INLINE static Op* parent_of(C* c) noexcept {
        return container_of<Op>(c,
                                [](Op* p) { return &*p->template awaited<Which>().op; });
    }

    template <class Sig>
    TH_INLINE static void* destination_for(Op& self) noexcept {
        return self.template dest<Which, Sig>();
    }
    TH_INLINE static auto env_for(Op& self) noexcept { return th::get_env(self.rcvr); }
    template <class Sig>
    TH_TC TH_INLINE static auto resume(Op& self) noexcept {
        TH_TR return self.template on<Which, Sig>();
    }
    // The awaited call is abandoned: its `function` goes, as when it
    // completes, and the body is abandoned in turn. A body here has nothing
    // else alive while it waits; one with locals would destroy them first.
    TH_INLINE static erased_handle abandon_for(Op& self) noexcept {
        self.template awaited<Which>().reset();
        return self.rcvr.abandon();
    }
};

// A sender whose operation is Body<R>{rcvr, args...}: how each hand-lowered
// body is returned by its factory. Args are pointers into the callee's object
// and the caller's curried arguments.
// A body that waits at once pushes itself whole on the strand and starts.
// The caller pops it without destroying it, so it must be dead at completion.
#if TH_MODE == TH_TAIL
template <class Body, class R, class... As>
TH_TC TH_INLINE no_operation push_and_start(R rcvr, As... as) noexcept {
    static_assert(std::is_trivially_destructible_v<Body> || dead_at_completion<Body>);
    void* p = frame_allocator_of(rcvr)->push(sizeof(Body), alignof(Body));
    auto* b = ::new (p) Body(std::move(rcvr), as...);
    TH_TR return b->start();
}
// A body that always completes before it would have to wait: in TAIL mode a
// Body on the machine stack would be gone before its completion's tail call,
// so such a body is written as a static function of its parts, with the
// receiver by value (Body::start_parts).
template <class Body, class R, class... As>
TH_TC TH_INLINE no_operation run_here(R rcvr, As... as) noexcept {
    TH_TR return Body::start_parts(std::move(rcvr), as...);
}
#else
template <class Body, class R, class... As>
TH_INLINE auto push_and_start(R rcvr, As... as) SLICE_PUSH_NOEXCEPT {
    static_assert(std::is_trivially_destructible_v<Body> || dead_at_completion<Body>);
    SLICE_WITH_FRAME(rcvr, Body, p, {
        auto* b = ::new (p) Body(std::move(rcvr), as...);
        return b->start();
    });
}
// A body that always completes before it would have to wait runs on the
// machine stack. The handle it returns points at its caller, not at it.
template <class Body, class R, class... As>
TH_INLINE auto run_here(R rcvr, As... as) noexcept {
    Body b(std::move(rcvr), as...);
    return b.start();
}
#endif

// submit runs the body's own submit if it has one (it completes on some
// paths before waiting), runs it here if it always completes inline, and
// otherwise pushes it and starts it. connect is for static composition.
template <template <class> class Body, class Sigs, class... Args>
struct body_sender {
    std::tuple<Args...> args;
    // A body that awaits a `function` forwards a failed frame allocation.
    template <class Env>
    static consteval auto get_completion_signatures() {
        if constexpr (allocator_reports<Env>) {
            return wire_sigs_t<Sigs>();
        } else {
            return Sigs();
        }
    }
    template <class R>
    Body<R> connect(R rcvr) && noexcept {
        return std::apply(
            [&](Args... as) { return Body<R>(std::move(rcvr), as...); }, args);
    }
    // For SLICE_ALLOC_CONNECT: the body whole, pushed and not started.
    template <class R>
    Body<R>* prepare(R rcvr) && {
        static_assert(std::is_trivially_destructible_v<Body<R>> || dead_at_completion<Body<R>>);
        void* p = frame_allocator_of(rcvr)->push(sizeof(Body<R>), alignof(Body<R>));
        return std::apply(
            [&](Args... as) { return ::new (p) Body<R>(std::move(rcvr), as...); }, args);
    }
#if TH_MODE == TH_TAIL
    // In TAIL mode the entry point hands over the parts by value (see
    // th::submits_by_parts): the arguments are pointers.
    using parts_t = std::tuple<Args...>;
    template <class R>
    TH_TC TH_INLINE static no_operation submit_parts(R rcvr, Args... as) noexcept {
        if constexpr (requires { Body<R>::submit(std::move(rcvr), as...); }) {
            TH_TR return Body<R>::submit(std::move(rcvr), as...);
        } else if constexpr (requires { Body<R>::completes_inline; }) {
            TH_TR return run_here<Body<R>>(std::move(rcvr), as...);
        } else {
            TH_TR return push_and_start<Body<R>>(std::move(rcvr), as...);
        }
    }
#endif
    template <class R>
    TH_INLINE auto submit(R rcvr) && SLICE_PUSH_NOEXCEPT {
        // Expanded in place rather than through std::apply, whose lambda Clang
        // left out of line: the receiver then crossed a call in memory, and a
        // three-pointer receiver (OUT's) was reloaded with a 16-byte load
        // spanning two 8-byte stores, which stalls store forwarding.
        return [&]<std::size_t... I>(std::index_sequence<I...>) __attribute__((always_inline)) {
            if constexpr (requires { Body<R>::submit(std::move(rcvr), std::get<I>(args)...); }) {
                return Body<R>::submit(std::move(rcvr), std::get<I>(args)...);
            } else if constexpr (requires { Body<R>::completes_inline; }) {
                return run_here<Body<R>>(std::move(rcvr), std::get<I>(args)...);
            } else {
                return push_and_start<Body<R>>(std::move(rcvr), std::get<I>(args)...);
            }
        }(std::index_sequence_for<Args...>());
    }
};

// ============================================================================
// The backing store: a leaf. `get` never fails; `fetch` fails with not_found.
// Inline, or from the event loop.
// ============================================================================
class mem_store final : public kv_store {
  public:
    std::map<str, str> data;
    bool               deferred = false;

    const str* lookup(const str& key) const {
        SLICE_NOTE_STACK(in);
        auto it = data.find(key);
        return it == data.end() ? nullptr : &it->second;
    }
    KV_OVERRIDE(get, get_fn, (KV_PARAM(str) key));
    KV_OVERRIDE(fetch, fetch_fn, (KV_PARAM(str) key));
};

template <bool Fetch>
struct mem_body {
    template <class R>
    struct op : task {
        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        const mem_store* self;
        str*             key;

        op(R r, const mem_store* s, str* k) noexcept : rcvr(std::move(r)), self(s), key(k) {}
        op(op&&) = delete;

        // value_t get(str key) const { co_return find(key); }
        // str fetch(str key) const {
        //   if (auto* v = lookup(key)) co_return *v;
        //   throw not_found{};       // the typed error
        // }
        TH_INLINE auto now() noexcept {
            const str* v = self->lookup(*key);
            if constexpr (!Fetch) {
                using sig = set_value_t(value_t);
                if (v) {
                    ::new (destination_of<R, sig>(rcvr)) value_t(*v);
                } else {
                    ::new (destination_of<R, sig>(rcvr)) value_t();
                }
                TH_TR return later<sig>(rcvr);
            } else {
                return either(
                    v != nullptr,
                    [&] {
                        ::new (destination_of<R, set_value_t(str)>(rcvr)) str(*v);
                        TH_TR return later<set_value_t(str)>(rcvr);
                    },
                    [&] {
                        ::new (destination_of<R, set_error_t(not_found)>(rcvr)) not_found{};
                        TH_TR return later<set_error_t(not_found)>(rcvr);
                    });
            }
        }
#if TH_MODE == TH_TAIL
        // now(), as a static function of the parts: inline, the op is a local
        // of submit, gone before the completion's tail call.
        TH_TC TH_INLINE static no_operation
        now_parts(R rcvr, const mem_store* self, str* key) noexcept {
            const str* v = self->lookup(*key);
            if constexpr (!Fetch) {
                using sig = set_value_t(value_t);
                if (v) {
                    ::new (destination_of<R, sig>(rcvr)) value_t(*v);
                } else {
                    ::new (destination_of<R, sig>(rcvr)) value_t();
                }
                TH_TR return later_from<sig>(std::move(rcvr));
            } else {
                if (v != nullptr) {
                    ::new (destination_of<R, set_value_t(str)>(rcvr)) str(*v);
                    TH_TR return later_from<set_value_t(str)>(std::move(rcvr));
                }
                ::new (destination_of<R, set_error_t(not_found)>(rcvr)) not_found{};
                TH_TR return later_from<set_error_t(not_found)>(std::move(rcvr));
            }
        }
        TH_TC static erased_result execute(void* p) noexcept {
            op* o = static_cast<op*>(p);
            TH_TR return now_parts(R(o->rcvr), o->self, o->key);
        }
        TH_TC TH_INLINE static no_operation
        submit(R rcvr, const mem_store* s, str* k) noexcept {
            if (s->deferred) {
                void* p = frame_allocator_of(rcvr)->push(sizeof(op), alignof(op));
                auto* o = ::new (p) op(std::move(rcvr), s, k);
                o->work = erased_handle(&execute, static_cast<void*>(o));
                g_loop.push(o);
                return {};
            }
            TH_TR return now_parts(std::move(rcvr), s, k);
        }
        TH_TC TH_INLINE auto start() & noexcept {
            if (self->deferred) {
                this->work = erased_handle(&execute, static_cast<void*>(this));
                g_loop.push(this);
                return no_operation{};
            }
            TH_TR return now_parts(R(rcvr), self, key);
        }
#else
        static erased_handle execute(void* p) noexcept { return settle(static_cast<op*>(p)->now()); }

        // Inline, the leaf keeps nothing and runs here; deferred, it keeps
        // its place in the queue, so it pushes itself.
        TH_INLINE static auto submit(R rcvr, const mem_store* s, str* k) SLICE_PUSH_NOEXCEPT {
            return either_pushing(
                s->deferred,
                [&] {
                    SLICE_WITH_FRAME(rcvr, op, p, {
                        auto* o = ::new (p) op(std::move(rcvr), s, k);
                        o->work = erased_handle(&execute, static_cast<void*>(o));
                        g_loop.push(o);
                        return no_operation{};
                    });
                },
                [&] {
                    op here(std::move(rcvr), s, k);
                    return here.now();
                });
        }

        TH_TC TH_INLINE auto start() & noexcept {
            return either(
                self->deferred,
                [&] {
                    this->work = erased_handle(&execute, static_cast<void*>(this));
                    g_loop.push(this);
                    return no_operation{};
                },
                [&] { return now(); });
        }
#endif
    };
};
template <class R>
using mem_get_op = typename mem_body<false>::template op<R>;
template <class R>
using mem_fetch_op = typename mem_body<true>::template op<R>;

// ============================================================================
// The cache.
//
//   value_t get(str key) const {
//     if (auto hit = entries_.find(key)) co_return hit;
//     auto value = co_await backing_->get(key);
//     if (value) entries_.insert(key, *value);
//     co_return value;
//   }
//   str fetch(str key) const { co_return co_await backing_->fetch(std::move(key)); }
// ============================================================================
class cache final : public kv_store {
  public:
    explicit cache(const kv_store* b, bool retain = true) : backing(b), retain_(retain) {}
    const kv_store*            backing;
    mutable std::map<str, str> entries; // a cache changes under a const interface

    value_t find(const str& key) const {
        auto it = entries.find(key);
        return it == entries.end() ? value_t() : value_t(it->second);
    }
    void insert(const str& key, const str& value) const {
        if (retain_) { // false keeps every lookup a miss, for the miss path
            entries.insert_or_assign(key, value);
        }
    }
    KV_OVERRIDE(get, get_fn, (KV_PARAM(str) key));
    KV_OVERRIDE(fetch, fetch_fn, (KV_PARAM(str) key));

  private:
    bool retain_;
};

template <class R>
struct cache_get_op {
    static constexpr bool dead_at_completion = true;

    using vsig = set_value_t(value_t);
    using ar   = await_rcvr<cache_get_op, 0>;

    [[no_unique_address]] receiver_member_t<R, cache_get_op> rcvr;
    const cache*           self;
    str*                   key;
    value_t*               value = nullptr; // the returned local, at the caller's destination
    await_slot<get_fn, ar> call;
    // The awaited call each await_rcvr<cache_get_op, Which> completes.
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }

    cache_get_op(R r, const cache* s, str* k) noexcept : rcvr(std::move(r)), self(s), key(k) {}
    cache_get_op(cache_get_op&&) = delete;

#if TH_MODE == TH_TAIL
    TH_TC TH_INLINE auto start() & noexcept {
        auto* hit = ::new (destination_of<R, vsig>(rcvr)) value_t(self->find(*key));
        if (hit->has_value()) {
            TH_TR return later<vsig>(rcvr);
        }
        std::destroy_at(hit); // `hit`'s scope ends
        TH_TR return miss();
    }
    TH_TC TH_INLINE static no_operation submit(R rcvr, const cache* s, str* k) noexcept {
        auto* hit = ::new (destination_of<R, vsig>(rcvr)) value_t(s->find(*k));
        if (hit->has_value()) {
            TH_TR return later_from<vsig>(std::move(rcvr));
        }
        std::destroy_at(hit);
        void* p =
            frame_allocator_of(rcvr)->push(sizeof(cache_get_op), alignof(cache_get_op));
        auto* b = ::new (p) cache_get_op(std::move(rcvr), s, k);
        TH_TR return b->miss();
    }
#else
    TH_TC TH_INLINE auto start() & noexcept {
        auto* hit = ::new (destination_of<R, vsig>(rcvr)) value_t(self->find(*key));
        return either(
            hit->has_value(),
            [&] { return later<vsig>(rcvr); },
            [&] {
                std::destroy_at(hit); // `hit`'s scope ends
                TH_TR return miss();
            });
    }
    // A hit keeps nothing; a miss pushes the frame for its wait.
    TH_INLINE static auto submit(R rcvr, const cache* s, str* k) SLICE_PUSH_NOEXCEPT {
        auto* hit = ::new (destination_of<R, vsig>(rcvr)) value_t(s->find(*k));
        return either_pushing(
            hit->has_value(),
            [&] { return later<vsig>(rcvr); },
            [&] {
                std::destroy_at(hit);
                SLICE_WITH_FRAME(rcvr, cache_get_op, p, {
                    auto* b = ::new (p) cache_get_op(std::move(rcvr), s, k);
                    return b->miss();
                });
            });
    }
#endif
    TH_TC TH_INLINE auto miss() noexcept {
        value = static_cast<value_t*>(destination_of<R, vsig>(rcvr));
        TH_TR return call.start([&] { return self->backing->get(str(*key)); }, ar(this));
    }

    // Anything but the value passes through to the caller.
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (same_as<Sig, vsig>) {
            return value;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        if constexpr (same_as<Sig, vsig>) {
            if (*value) {
                self->insert(*key, **value);
            }
        }
        TH_TR return later<Sig>(rcvr);
    }
};

// A layer that passes everything through: `co_return co_await inner(...)`.
template <class Fn, class Iface, auto Member, class R>
struct pass_op {
    static constexpr bool dead_at_completion = true;

    using ar = await_rcvr<pass_op, 0>;

    [[no_unique_address]] receiver_member_t<R, pass_op> rcvr;
    const Iface*       inner;
    str*               key;
    await_slot<Fn, ar> call;
    // The awaited call each await_rcvr<pass_op, Which> completes.
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }

    pass_op(R r, const Iface* i, str* k) noexcept : rcvr(std::move(r)), inner(i), key(k) {}
    pass_op(pass_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return (inner->*Member)(std::move(*key)); },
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

// ============================================================================
// A pass-through layer, for chains of them.
//
//   str fetch(str key) const { ++calls_; co_return co_await inner_->fetch(std::move(key)); }
//   value_t get(str key) const { ++calls_; co_return co_await inner_->get(std::move(key)); }
// ============================================================================
// The same layer written as P4223's examples are: a function, not a coroutine,
// that returns its callee's `function`. Connecting it connects the callee.
//
//   fetch_fn fetch(str key) const { ++calls_; return inner_->fetch(std::move(key)); }
class eager_pass final : public kv_store {
  public:
    explicit eager_pass(const kv_store* i) : inner(i) {}
    const kv_store* inner;
    mutable long    calls = 0;
    KV_OVERRIDE(get, get_fn, (KV_PARAM(str) key));
    KV_OVERRIDE(fetch, fetch_fn, (KV_PARAM(str) key));
};

class pass_store final : public kv_store {
  public:
    explicit pass_store(const kv_store* i) : inner(i) {}
    const kv_store* inner;
    mutable long    calls = 0;
    KV_OVERRIDE(get, get_fn, (KV_PARAM(str) key));
    KV_OVERRIDE(fetch, fetch_fn, (KV_PARAM(str) key));
};

// ============================================================================
// Two tiers: fall back to a second backend on a typed error (fetch), or on
// an empty answer (get, a middle that filters a value).
//
//   str fetch(str key) const {
//     try { co_return co_await primary_->fetch(key); }
//     catch (not_found) { co_return co_await secondary_->fetch(std::move(key)); }
//   }
//   value_t get(str key) const {
//     if (auto v = co_await primary_->get(key)) co_return v;
//     co_return co_await secondary_->get(std::move(key));
//   }
// ============================================================================
class two_tier final : public kv_store {
  public:
    two_tier(const kv_store* p, const kv_store* s) : primary(p), secondary(s) {}
    const kv_store* primary;
    const kv_store* secondary;
    KV_OVERRIDE(get, get_fn, (KV_PARAM(str) key));
    KV_OVERRIDE(fetch, fetch_fn, (KV_PARAM(str) key));
};

template <class R>
struct tier_fetch_op {
    static constexpr bool dead_at_completion = true;

    using a1 = await_rcvr<tier_fetch_op, 0>;
    using a2 = await_rcvr<tier_fetch_op, 1>;

    [[no_unique_address]] receiver_member_t<R, tier_fetch_op> rcvr;
    const two_tier*          self;
    str*                     key;
    uninit<not_found>        caught; // the handler's error
    await_slot<fetch_fn, a1> first;
    await_slot<fetch_fn, a2> second;
    // The awaited call each await_rcvr<tier_fetch_op, Which> completes.
    template <int Which>
    TH_INLINE auto& awaited() noexcept {
        if constexpr (Which == 0) {
            return first;
        } else {
            return second;
        }
    }

    tier_fetch_op(R r, const two_tier* s, str* k) noexcept : rcvr(std::move(r)), self(s), key(k) {}
    tier_fetch_op(tier_fetch_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return first.start([&] { return self->primary->fetch(str(*key)); },
                                 a1(this));
    }
    template <int W, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (W == 0 && same_as<Sig, set_error_t(not_found)>) {
            return &caught.value;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int W, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        if constexpr (W == 0) {
            first.reset();
            if constexpr (same_as<Sig, set_error_t(not_found)>) {
                std::destroy_at(&caught.value);
                TH_TR return second.start_later(
                    [&] { return self->secondary->fetch(std::move(*key)); }, a2(this));
            } else {
                TH_TR return later<Sig>(rcvr);
            }
        } else {
            second.reset();
            TH_TR return later<Sig>(rcvr);
        }
    }
};

template <class R>
struct tier_get_op {
    static constexpr bool dead_at_completion = true;

    using vsig = set_value_t(value_t);
    using a1   = await_rcvr<tier_get_op, 0>;
    using a2   = await_rcvr<tier_get_op, 1>;

    [[no_unique_address]] receiver_member_t<R, tier_get_op> rcvr;
    const two_tier*        self;
    str*                   key;
    value_t*               v = nullptr; // the returned local
    await_slot<get_fn, a1> first;
    await_slot<get_fn, a2> second;
    // The awaited call each await_rcvr<tier_get_op, Which> completes.
    template <int Which>
    TH_INLINE auto& awaited() noexcept {
        if constexpr (Which == 0) {
            return first;
        } else {
            return second;
        }
    }

    tier_get_op(R r, const two_tier* s, str* k) noexcept : rcvr(std::move(r)), self(s), key(k) {}
    tier_get_op(tier_get_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        v = static_cast<value_t*>(destination_of<R, vsig>(rcvr));
        TH_TR return first.start([&] { return self->primary->get(str(*key)); }, a1(this));
    }
    template <int W, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (W == 0 && same_as<Sig, vsig>) {
            return v;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int W, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        if constexpr (W == 0 && !same_as<Sig, vsig>) {
            first.reset();
            TH_TR return later<Sig>(rcvr);
        } else if constexpr (W == 0) {
            first.reset();
#if TH_MODE == TH_TAIL
            if (v->has_value()) {
                TH_TR return later<vsig>(rcvr);
            }
            std::destroy_at(v); // `v`'s scope ends
            TH_TR return second.start_later(
                [this] { return self->secondary->get(std::move(*key)); }, a2(this));
#else
            return either(
                v->has_value(),
                [&] { return later<vsig>(rcvr); },
                [&] {
                    std::destroy_at(v); // `v`'s scope ends
                    TH_TR return second.start_later(
                        [&] { return self->secondary->get(std::move(*key)); }, a2(this));
                });
#endif
        } else {
            second.reset();
            TH_TR return later<Sig>(rcvr);
        }
    }
};

// ============================================================================
// A default for a typed error: the error is filtered, the value passes
// through.
//
//   str get_or(str key, str fallback) const {
//     try { co_return co_await backing_->fetch(std::move(key)); }
//     catch (not_found) { co_return std::move(fallback); }
//   }
// ============================================================================
class with_default final : public defaulting {
  public:
    explicit with_default(const kv_store* b) : backing(b) {}
    const kv_store* backing;
    KV_OVERRIDE(get_or, get_or_fn, (KV_PARAM(str) key, KV_PARAM(str) fallback));
};

template <class R>
struct get_or_op {
    static constexpr bool dead_at_completion = true;

    using vsig = set_value_t(str);
    using ar   = await_rcvr<get_or_op, 0>;

    [[no_unique_address]] receiver_member_t<R, get_or_op> rcvr;
    const with_default*      self;
    str*                     key;
    str*                     fallback;
    uninit<not_found>        caught;
    await_slot<fetch_fn, ar> call;
    // The awaited call each await_rcvr<get_or_op, Which> completes.
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }

    get_or_op(R r, const with_default* s, str* k, str* f) noexcept
        : rcvr(std::move(r)), self(s), key(k), fallback(f) {}
    get_or_op(get_or_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return self->backing->fetch(std::move(*key)); },
                                ar(this));
    }
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (same_as<Sig, set_error_t(not_found)>) {
            return &caught.value;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        if constexpr (same_as<Sig, set_error_t(not_found)>) {
            std::destroy_at(&caught.value);
            ::new (destination_of<R, vsig>(rcvr)) str(std::move(*fallback));
            TH_TR return later<vsig>(rcvr);
        } else {
            TH_TR return later<Sig>(rcvr);
        }
    }
};

// ============================================================================
// Five completions: a leaf that can fail three ways or stop, and a layer
// that passes them all through.
// ============================================================================
class mem5_store final : public kv5_store {
  public:
    std::map<str, str> data;
    KV_OVERRIDE(fetch, fetch5_fn, (KV_PARAM(str) key));
};

template <class R>
struct mem5_op {
    static constexpr bool completes_inline = true;

    [[no_unique_address]] receiver_member_t<R, mem5_op> rcvr;
    const mem5_store* self;
    str*              key;
    mem5_op(R r, const mem5_store* s, str* k) noexcept : rcvr(std::move(r)), self(s), key(k) {}
    mem5_op(mem5_op&&) = delete;

    // A copy that throws ends the program: the function declares no
    // exception_ptr error, as none of the slice's functions do.
    template <class Sig, class... Xs>
    TH_INLINE auto finish(Xs&&... xs) noexcept {
        if constexpr (has_payload<Sig>) {
            construct_payload<Sig>(destination_of<R, Sig>(rcvr), std::forward<Xs>(xs)...);
        }
        TH_TR return later<Sig>(rcvr);
    }
    // str fetch(str key) const {
    //   switch (classify(key)) {
    //     case timeout: throw timed_out{5};  case bad: throw corrupt{1};
    //     case stop: co_yield stopped;       case absent: throw not_found{};
    //     default: co_return data_.at(key);
    //   }
    // }
    TH_TC TH_INLINE auto start() & noexcept {
        auto it   = self->data.find(*key);
        int  kind = it != self->data.end() ? 0
                    : *key == str("k-timeout") ? 1
                    : *key == str("k-corrupt") ? 2
                    : *key == str("k-stop")    ? 3
                                               : 4;
        return by_index<5>(kind, [&]<std::size_t I>() {
            if constexpr (I == 0) {
                return finish<set_value_t(str)>(it->second);
            } else if constexpr (I == 1) {
                return finish<set_error_t(timed_out)>(timed_out{5});
            } else if constexpr (I == 2) {
                return finish<set_error_t(corrupt)>(corrupt{1});
            } else if constexpr (I == 3) {
                return finish<set_stopped_t()>();
            } else {
                return finish<set_error_t(not_found)>(not_found{});
            }
        });
    }
#if TH_MODE == TH_TAIL
    // start(), as a static function of the parts (see run_here).
    TH_TC TH_INLINE static no_operation
    start_parts(R rcvr, const mem5_store* self, str* key) noexcept {
        auto it = self->data.find(*key);
        if (it != self->data.end()) {
            ::new (destination_of<R, set_value_t(str)>(rcvr)) str(it->second);
            TH_TR return later_from<set_value_t(str)>(std::move(rcvr));
        }
        if (*key == str("k-timeout")) {
            ::new (destination_of<R, set_error_t(timed_out)>(rcvr)) timed_out{5};
            TH_TR return later_from<set_error_t(timed_out)>(std::move(rcvr));
        }
        if (*key == str("k-corrupt")) {
            ::new (destination_of<R, set_error_t(corrupt)>(rcvr)) corrupt{1};
            TH_TR return later_from<set_error_t(corrupt)>(std::move(rcvr));
        }
        if (*key == str("k-stop")) {
            TH_TR return later_from<set_stopped_t()>(std::move(rcvr));
        }
        ::new (destination_of<R, set_error_t(not_found)>(rcvr)) not_found{};
        TH_TR return later_from<set_error_t(not_found)>(std::move(rcvr));
    }
#endif
};

class pass5_store final : public kv5_store {
  public:
    explicit pass5_store(const kv5_store* i) : inner(i) {}
    const kv5_store* inner;
    KV_OVERRIDE(fetch, fetch5_fn, (KV_PARAM(str) key));
};

// ============================================================================
// An immovable value through a middle that filters.
//
//   pinned fetch(str key) const;              // pinned(42), or not_found
//   pinned get_or(str key) const {
//     try { co_return co_await backing_->fetch(std::move(key)); }
//     catch (not_found) { co_return pinned(7); }
//   }
// ============================================================================
class pinned_mem final : public pinned_store {
  public:
    KV_OVERRIDE(fetch, pinned_fn, (KV_PARAM(str) key));
};
class pinned_default final : public pinned_defaulting {
  public:
    explicit pinned_default(const pinned_store* b) : backing(b) {}
    const pinned_store* backing;
    KV_OVERRIDE(get_or, pinned_value_fn, (KV_PARAM(str) key));
};

template <class R>
struct pinned_fetch_op {
    static constexpr bool completes_inline = true;

    [[no_unique_address]] receiver_member_t<R, pinned_fetch_op> rcvr;
    str* key;
    pinned_fetch_op(R r, const pinned_mem*, str* k) noexcept : rcvr(std::move(r)), key(k) {}
    pinned_fetch_op(pinned_fetch_op&&) = delete;
#if TH_MODE == TH_TAIL
    TH_TC TH_INLINE static no_operation
    start_parts(R rcvr, const pinned_mem*, str* key) noexcept {
        if (*key == str("k1")) {
            ::new (destination_of<R, set_value_t(pinned)>(rcvr)) pinned(42);
            TH_TR return later_from<set_value_t(pinned)>(std::move(rcvr));
        }
        ::new (destination_of<R, set_error_t(not_found)>(rcvr)) not_found{};
        TH_TR return later_from<set_error_t(not_found)>(std::move(rcvr));
    }
#endif
    TH_TC TH_INLINE auto start() & noexcept {
        return either(
            *key == str("k1"),
            [&] {
                ::new (destination_of<R, set_value_t(pinned)>(rcvr)) pinned(42);
                TH_TR return later<set_value_t(pinned)>(rcvr);
            },
            [&] {
                ::new (destination_of<R, set_error_t(not_found)>(rcvr)) not_found{};
                TH_TR return later<set_error_t(not_found)>(rcvr);
            });
    }
};

template <class R>
struct pinned_get_or_op {
    static constexpr bool dead_at_completion = true;

    using vsig = set_value_t(pinned);
    using ar   = await_rcvr<pinned_get_or_op, 0>;
    [[no_unique_address]] receiver_member_t<R, pinned_get_or_op> rcvr;
    const pinned_default*     self;
    str*                      key;
    uninit<not_found>         caught;
    await_slot<pinned_fn, ar> call;
    // The awaited call each await_rcvr<pinned_get_or_op, Which> completes.
    template <int>
    TH_INLINE auto& awaited() noexcept {
        return call;
    }
    pinned_get_or_op(R r, const pinned_default* s, str* k) noexcept
        : rcvr(std::move(r)), self(s), key(k) {}
    pinned_get_or_op(pinned_get_or_op&&) = delete;

    TH_TC TH_INLINE auto start() & noexcept {
        TH_TR return call.start([&] { return self->backing->fetch(std::move(*key)); },
                                ar(this));
    }
    template <int, class Sig>
    TH_INLINE void* dest() noexcept {
        if constexpr (same_as<Sig, set_error_t(not_found)>) {
            return &caught.value;
        } else {
            return destination_of<R, Sig>(rcvr);
        }
    }
    template <int, class Sig>
    TH_TC TH_INLINE auto on() noexcept {
        call.reset();
        if constexpr (same_as<Sig, set_error_t(not_found)>) {
            std::destroy_at(&caught.value);
            ::new (destination_of<R, vsig>(rcvr)) pinned(7);
            TH_TR return later<vsig>(rcvr);
        } else {
            TH_TR return later<Sig>(rcvr);
        }
    }
};

template <class R>
using cache_fetch_op = pass_op<fetch_fn, kv_store, &kv_store::fetch, R>;
template <class R>
using pass_fetch_op = pass_op<fetch_fn, kv_store, &kv_store::fetch, R>;
template <class R>
using pass_get_op = pass_op<get_fn, kv_store, &kv_store::get, R>;
template <class R>
using pass5_op = pass_op<fetch5_fn, kv5_store, &kv5_store::fetch, R>;

// ============================================================================
// A function whose factory returns an ordinary composed sender rather than a
// hand-lowered body: its operation owns a string, so it isn't dead at
// completion, and submit pushes it inside a wrapper that destroys it.
//
//   str value() const { co_return co_await then(just(str("value-g")), id); }
// ============================================================================
using generic_fn = function<str_sigs>;
class generic_src {
  public:
    generic_fn value() const;
};

// ============================================================================
// The root: a strand on the machine stack, and the root's state.
// ============================================================================
struct root_env {
    strand*            sp;
    TH_INLINE strand* query(get_frame_allocator_t) const noexcept { return sp; }
};
// A root whose frame allocator reports a failed push (SLICE_PUSH_POLICY).
struct reporting_root_env {
    strand*              sp;
    TH_INLINE reporting query(get_frame_allocator_t) const noexcept { return {sp}; }
};

// The root's state: where the result goes, and the strand, which the
// root's environment offers as the frame allocator.
template <class Sigs>
struct slice_root_state : root_state<Sigs> {
    explicit slice_root_state(strand* p) noexcept : sp(p) {}
    strand* sp;
#ifdef SLICE_PUSH_ABANDON
    bool abandoned = false; // the call was abandoned
#endif
};

template <class Sigs, class Env = root_env>
struct slice_root_rcvr : operation_handle<slice_root_rcvr<Sigs, Env>, slice_root_state<Sigs>> {
    using state_t = slice_root_state<Sigs>;
    using base_t  = operation_handle<slice_root_rcvr, state_t>;

    explicit slice_root_rcvr(state_t* s) noexcept : base_t(s) {}
    slice_root_rcvr(slice_root_rcvr&&) noexcept = default;
    slice_root_rcvr(const slice_root_rcvr&)     = delete;

  private:
    friend base_t;

    TH_INLINE static Env env_for(state_t& self) noexcept { return {self.sp}; }
#ifdef SLICE_PUSH_ABANDON
    TH_INLINE static no_operation abandon_for(state_t& self) noexcept {
        self.abandoned = true;
        return {};
    }
#endif
    template <class Sig>
    TH_INLINE static void* destination_for(state_t& self) noexcept {
        return self.storage.address();
    }
    template <class Sig>
    TH_TC TH_INLINE static no_operation resume(state_t& self) noexcept {
        self.which = int(index_in<Sig, typename state_t::list>);
        return {};
    }
};

// Connect s to a root, run it and the event loop until nothing is left,
// then call use(state).
// Env is the root's environment, and prepare(strand&) sets the strand up
// before anything is connected (capped, or told to report failures).
template <class Env, class S, class Use, class Prepare>
void run_slice_in(S&& s, Use use, Prepare prepare) {
    alignas(std::max_align_t) std::byte stack[4096];
    strand                              sp(stack, sizeof stack);
    prepare(sp);
    using Sigs = completions_of_t<S, Env>;
    slice_root_state<Sigs> st(&sp);
    {
        auto op = th::connect(std::forward<S>(s), slice_root_rcvr<Sigs, Env>(&st));
        th::run(th::start(op));
        g_loop.drain();
    }
    use(st);
}
template <class S, class Use>
TH_INLINE void run_slice(S&& s, Use use) {
    run_slice_in<root_env>(std::forward<S>(s), use, [](strand&) {});
}

} // namespace kv
