// The C++26 baselines: kv_store's spine written twice more with what C++26
// and P4223R2 offer today, to be measured in the same binary as the slice.
//
//   tk   each function is a coroutine returning std::execution::task
//        (stdexec's), with the direct-style source the slice's bodies are
//        lowered from. A typed error leaves with co_yield with_error(e) and
//        reaches an awaiting coroutine as an exception.
//   fn   each function returns P4223R2's `function` (stdexec's
//        exec::function), and its body is composed from sender algorithms,
//        as the paper's examples are. A typed error is a set_error
//        completion all the way.
//
// Both declare exactly the slice's completions: no exception_ptr error and,
// for fn, no stopped. An exception that escapes a body ends the program, as
// in the slice. (task always declares set_stopped.)
//
// The allocator is the second variable (C26_ALLOC):
//   0  the default: std::allocator, so every frame is a call to operator new
//   1  the slice's own strand, as an allocator. For tk it's passed to every
//      coroutine as a leading allocator_arg argument, which changes the
//      interface's signatures; for fn the caller's environment offers it as
//      the frame allocator, and each `function` names it in queries<> so
//      that it reaches the callee's own calls.
#pragma once
#include "kv.hpp"

#include <exec/function.hpp>
#include <exec/get_frame_allocator.hpp>
#include <exec/variant_sender.hpp>
#include <stdexec/execution.hpp>

#include <map>
#include <memory>

//   2  the strand again, but as the default build finds its allocator: fn
//      doesn't name it in queries<>, so it crosses each `function` erased,
//      its allocate isn't noexcept (it still never throws), and fn declares
//      exception_ptr. Against 0 this changes only where frames come from;
//      against 1, only how the allocator and its failure are carried.
//   3  the strand, named in queries<> as in 1, but its allocate isn't
//      noexcept (it still never throws), so fn isn't declared noexcept and
//      declares exception_ptr. Against 1 this changes only that a frame
//      allocation might throw.
#ifndef C26_ALLOC
    #define C26_ALLOC 0
#endif

namespace c26 {

namespace ex = STDEXEC;
using kv::not_found;
using kv::value_t;

// ---- the strand as a C++ allocator ------------------------------------------
// Frames are freed in the reverse of the order they were allocated in, so
// deallocate pops back to the frame's own address.
template <class T>
struct strand_allocator {
    using value_type = T;
    th::strand* sp   = nullptr;
    strand_allocator() noexcept = default;
    explicit strand_allocator(th::strand* s) noexcept : sp(s) {}
    template <class U>
    strand_allocator(const strand_allocator<U>& o) noexcept : sp(o.sp) {}
    // noexcept as the slice's own pushes are: a slab that can't be allocated
    // ends the program.
    T* allocate(std::size_t n) noexcept(C26_ALLOC == 1) {
        return static_cast<T*>(sp->push(n * sizeof(T), alignof(std::max_align_t)));
    }
    void deallocate(T* p, std::size_t) noexcept { sp->pop_to(p); }
    template <class U>
    bool operator==(const strand_allocator<U>& o) const noexcept {
        return sp == o.sp;
    }
};

#if C26_ALLOC
using alloc_t = strand_allocator<std::byte>;
    // What a coroutine's parameter list starts with, and what its caller passes.
    #define C26_ALLOC_PARAM std::allocator_arg_t, c26::alloc_t alloc,
    #define C26_ALLOC_ARG std::allocator_arg, alloc,
    #define C26_ROOT_ALLOC_ARG(sp) std::allocator_arg, c26::alloc_t(sp),
#else
using alloc_t = std::allocator<std::byte>;
    #define C26_ALLOC_PARAM
    #define C26_ALLOC_ARG
    #define C26_ROOT_ALLOC_ARG(sp)
#endif

// ============================================================================
// tk: coroutines returning task
// ============================================================================
namespace tk {

struct plain_env {
    using allocator_type       = alloc_t;
    using start_scheduler_type = ex::inline_scheduler;
    using error_types          = ex::completion_signatures<>;
};
struct fetch_env {
    using allocator_type       = alloc_t;
    using start_scheduler_type = ex::inline_scheduler;
    using error_types          = ex::completion_signatures<ex::set_error_t(not_found)>;
};
using get_task   = ex::task<value_t, plain_env>;
using str_task   = ex::task<str, plain_env>;
using fetch_task = ex::task<str, fetch_env>;

// A member function that is a coroutine: R name(params) const. stdexec's
// task finds a coroutine's allocator only where allocator_arg is the
// coroutine's first parameter, and a member function's first parameter is
// its object. So in the strand build each member function forwards to a
// static coroutine, name_co(allocator_arg, alloc, self, params), at the cost
// of a call and one more move of each argument.
#if C26_ALLOC
    #define C26_TK_MEMBER(R, name, ...) \
        R        name(std::allocator_arg_t, c26::alloc_t alloc, __VA_ARGS__) const; \
        static R name##_co(std::allocator_arg_t, c26::alloc_t alloc, const self_t& self, __VA_ARGS__)
    #define C26_TK_VIRTUAL(R, name, ...) \
        virtual R name(std::allocator_arg_t, c26::alloc_t alloc, __VA_ARGS__) const
#else
    #define C26_TK_MEMBER(R, name, ...) R name(__VA_ARGS__) const
    #define C26_TK_VIRTUAL(R, name, ...) virtual R name(__VA_ARGS__) const
#endif

struct kv_store {
    C26_TK_VIRTUAL(get_task, get, str key)     = 0;
    C26_TK_VIRTUAL(fetch_task, fetch, str key) = 0;
    virtual ~kv_store()                        = default;
};

class mem_store final : public kv_store {
  public:
    using self_t = mem_store;
    std::map<str, str> data;
    C26_TK_MEMBER(get_task, get, str key);
    C26_TK_MEMBER(fetch_task, fetch, str key);
};

class cache final : public kv_store {
  public:
    using self_t = cache;
    explicit cache(const kv_store* b, bool r = true) : backing(b), retain(r) {}
    const kv_store*            backing;
    bool                       retain;
    mutable std::map<str, str> entries;
    C26_TK_MEMBER(get_task, get, str key);
    C26_TK_MEMBER(fetch_task, fetch, str key);
};

class pass_store final : public kv_store {
  public:
    using self_t = pass_store;
    explicit pass_store(const kv_store* i) : inner(i) {}
    const kv_store* inner;
    mutable long    calls = 0;
    C26_TK_MEMBER(get_task, get, str key);
    C26_TK_MEMBER(fetch_task, fetch, str key);
};

class two_tier final : public kv_store {
  public:
    using self_t = two_tier;
    two_tier(const kv_store* p, const kv_store* s) : primary(p), secondary(s) {}
    const kv_store* primary;
    const kv_store* secondary;
    C26_TK_MEMBER(get_task, get, str key);
    C26_TK_MEMBER(fetch_task, fetch, str key);
};

struct defaulting {
    C26_TK_VIRTUAL(str_task, get_or, str key, str fallback) = 0;
    virtual ~defaulting()                                   = default;
};
class with_default final : public defaulting {
  public:
    using self_t = with_default;
    explicit with_default(const kv_store* b) : backing(b) {}
    const kv_store* backing;
    C26_TK_MEMBER(str_task, get_or, str key, str fallback);
};

} // namespace tk

// ============================================================================
// fn: P4223R2's `function` over composed senders
// ============================================================================
namespace fn {

// With std::allocator, connecting a `function` can throw (it allocates the
// callee's frame), so a `function` whose body connects another one inside
// let_value or let_error can fail with an exception_ptr, and has to declare
// it. The strand's allocate is noexcept, and the declarations are then
// exactly the slice's.
#if C26_ALLOC == 3
    #define C26_FN_NOEXCEPT
#else
    #define C26_FN_NOEXCEPT noexcept
#endif
#if C26_ALLOC == 1 || C26_ALLOC == 3
    // The frame allocator the `function` forwards through its erasure.
    #define C26_FN_QUERIES , exec::queries<c26::alloc_t(exec::get_frame_allocator_t) noexcept>
#else
    #define C26_FN_QUERIES
#endif
#if C26_ALLOC == 1
    #define C26_FN_EPTR
#else
    #define C26_FN_EPTR , ex::set_error_t(std::exception_ptr)
#endif

using get_fn =
    exec::function<ex::sender_tag(str) const & C26_FN_NOEXCEPT,
                   ex::completion_signatures<ex::set_value_t(value_t) C26_FN_EPTR> C26_FN_QUERIES>;
using fetch_fn =
    exec::function<ex::sender_tag(str) const & C26_FN_NOEXCEPT,
                   ex::completion_signatures<ex::set_value_t(str),
                                             ex::set_error_t(not_found) C26_FN_EPTR> C26_FN_QUERIES>;
using get_or_fn =
    exec::function<ex::sender_tag(str, str) const & C26_FN_NOEXCEPT,
                   ex::completion_signatures<ex::set_value_t(str) C26_FN_EPTR> C26_FN_QUERIES>;

// A let_error handler for not_found. Where an exception_ptr is declared, it
// passes through.
template <class F>
struct on_not_found {
    F    f;
    auto operator()(not_found e) noexcept { return f(e); }
#if C26_ALLOC != 1
    auto operator()(std::exception_ptr e) noexcept { return ex::just_error(std::move(e)); }
#endif
};
template <class F>
on_not_found(F) -> on_not_found<F>;

struct kv_store {
    virtual get_fn   get(str key) const   = 0;
    virtual fetch_fn fetch(str key) const = 0;
    virtual ~kv_store()                   = default;
};

class mem_store final : public kv_store {
  public:
    std::map<str, str> data;
    const str*         lookup(const str& key) const noexcept {
        auto it = data.find(key);
        return it == data.end() ? nullptr : &it->second;
    }
    get_fn   get(str key) const override;
    fetch_fn fetch(str key) const override;
};

class cache final : public kv_store {
  public:
    explicit cache(const kv_store* b, bool r = true) : backing(b), retain(r) {}
    const kv_store*            backing;
    bool                       retain;
    mutable std::map<str, str> entries;
    get_fn                     get(str key) const override;
    fetch_fn                   fetch(str key) const override;
};

class pass_store final : public kv_store {
  public:
    explicit pass_store(const kv_store* i) : inner(i) {}
    const kv_store* inner;
    mutable long    calls = 0;
    get_fn          get(str key) const override;
    fetch_fn        fetch(str key) const override;
};

class two_tier final : public kv_store {
  public:
    two_tier(const kv_store* p, const kv_store* s) : primary(p), secondary(s) {}
    const kv_store* primary;
    const kv_store* secondary;
    get_fn          get(str key) const override;
    fetch_fn        fetch(str key) const override;
};

struct defaulting {
    virtual get_or_fn get_or(str key, str fallback) const = 0;
    virtual ~defaulting()                                 = default;
};
class with_default final : public defaulting {
  public:
    explicit with_default(const kv_store* b) : backing(b) {}
    const kv_store* backing;
    get_or_fn       get_or(str key, str fallback) const override;
};

} // namespace fn

// ============================================================================
// The root: a C++26 receiver that records which completion arrived, over an
// environment with an inline scheduler and, in the strand build, the strand
// as the allocator and the frame allocator.
// ============================================================================
struct root_env {
    th::strand* sp;
    ex::inline_scheduler query(ex::get_scheduler_t) const noexcept { return {}; }
    ex::inline_scheduler query(ex::get_start_scheduler_t) const noexcept { return {}; }
#if C26_ALLOC
    alloc_t query(ex::get_allocator_t) const noexcept { return alloc_t(sp); }
    alloc_t query(exec::get_frame_allocator_t) const noexcept { return alloc_t(sp); }
#endif
};

// which: 0 a value, 1 an error, 2 stopped. Text is kept only when asked for.
struct root_state {
    th::strand*  sp;
    int          which = -1;
    std::string* text  = nullptr;
};

inline std::string text_of(const str& s) {
#ifdef SLICE_COUNT
    return s.s;
#else
    return s;
#endif
}
inline std::string text_of(const value_t& v) { return v ? text_of(*v) : std::string("(empty)"); }
inline std::string text_of(int v) { return std::to_string(v); }
inline std::string text_of(not_found) { return "error:not_found"; }
inline std::string text_of(const std::exception_ptr&) { return "error:exception"; }

struct root_rcvr {
    using receiver_concept = ex::receiver_tag;
    root_state* st;

    template <class V>
    void set_value(V&& v) noexcept {
        st->which = 0;
        if (st->text) {
            *st->text = text_of(v);
        }
    }
    template <class E>
    void set_error(E&& e) noexcept {
        st->which = 1;
        if (st->text) {
            *st->text = text_of(e);
        }
    }
    void     set_stopped() noexcept { st->which = 2; }
    root_env get_env() const noexcept { return {st->sp}; }
};

// Connect the sender make(sp) returns to a root and start it. Everything
// here completes inline, so there's no loop to drain.
template <class Make>
TH_INLINE void run_root(Make make, std::string* text, int* which) {
    TH_INDETERMINATE alignas(std::max_align_t) std::byte stack[4096];
    th::strand                          sp(stack, sizeof stack);
    root_state                          st{&sp, -1, text};
    {
        auto op = ex::connect(make(&sp), root_rcvr{&st});
        ex::start(op);
    }
    *which = st.which;
}

} // namespace c26
