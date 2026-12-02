# The slice: the asynchronous calling convention end to end (2026-11-28; tail returns 2026-12-02)

One thin end-to-end slice of the asynchronous calling convention, built on
one `operation_handle` strategy: typed handles, with VARIANT's `choice` as
the merge and TYPED one build switch away. It puts together what earlier
experiments measured one question at a time:

- `start` returns a handle, and the handle protocol is `typed-handle/`'s,
  copied unchanged as this directory's first commit;
- a stand-in `function` that keeps P4223's constructor and hides the
  entry, generating it from the factory's type (as `kv-handle/`'s `hfn`
  did);
- frames on an async stack, a basic library implementation offered as the
  frame allocator: each callee pushes only what it keeps past the call,
  and its frame is released when it completes;
- results constructed where the caller wants them, across the erasure, in
  four designs (W-163, the deciding experiment for `kv-dest/`'s 3A, 4A
  and 5A, folded into the slice);
- kv_store's spine as bodies, each hand-lowered as a compiler would lower
  its direct-style source.

Everything under "Observed" was run or measured. "Reading" is inference.

## Questions

What the slice is for, and where each question stands. The numbers in
"Evidence" are the findings under "Observed"; R1 to R9 are the readings.
"Answered" means the slice has measured something and a reading says what
it means. None of the readings has been ruled on, except where it says so.
A question with a ruling moves to "Ruled".

The slice is a lab bench. It keeps every design it compares buildable, the
losing ones included, because they're the evidence. A polished
implementation of the designs that win belongs in a directory of its own,
citing a tagged commit of this one.

### Ruled

Ian's rulings, 2026-11-28.

| # | Question | Ruling | What the slice found | Evidence |
|---|---|---|---|---|
| 2 | Which destination design: 3A, 4A or 5A (W-163)? | 4A. | 4A, chained (`CHAIN`). It's within noise of the pointer tables, for one more indirect branch per layer. Resolving once at `start` (`ONCE`) is worse everywhere. Measured since the ruling: with retpolines it takes 25% to 38% longer than the pointer tables, and with kCFI nothing measurable (59 to 61; R13). | 6 to 9, 25, 49, 59 to 61; R1, R13 |
| 4 | TYPED or VARIANT as the merge? | VARIANT, particularly because a firewall is an escape hatch to TYPED's erasure where it's needed. | Behind `function`s they compile to the same code. VARIANT's build time grows much faster than a chain's depth. Its object code is smaller than TYPED's in composed chains (63). | 5, 19, 63; R5 |

### Asked of the slice from the start

| # | Question | Status | Answer | Evidence |
|---|---|---|---|---|
| 1 | Does the design work end to end? | Answered | Yes, with hand-lowered bodies: on one strand, and with forks on strands of their own, a completion on another thread and a stop request crossing `function`s. Results never move across a `function`, an immovable value through a filtering middle included. No heap use while the frames fit the strand's first slab. | 1, 2, 4, 73 to 75 |
| 3 | Is the frame allocated in `connect` or in `start` (W-161)? | Evidence in hand; Ian: allocating in `start` seems important, but the argument isn't ready while 22 is open | `start`, on cost, and callee-pushed frames need it. All three cells are built: allocated at `start` and reported as a completion, in `connect` and thrown, in `connect` and kept for `start`. For a direct-style body they differ only in how the outermost call's own frame fails, because a body connects its callee while it runs. They differ at every depth only for a chain of functions that return their callee's `function`. Allocating in `connect` costs 30 to 34 instructions and an indirect branch more a layer, and about twice the code. | 10, 13, 33, 38 to 44, 55 to 57; R2, R9, R11 |
| 5 | Does a firewall that erases only handles contain VARIANT's build time? | Answered | Yes, for one indirect branch per crossing. | 19, 20 |
| 6 | What does a call cost against the synchronous call? | Answered: not parity | 1.7 to 2.7 times the instructions (GCC). Per erased layer, 164 to 168 instructions and 4 indirect branches against 59 and 1. | 16, 17, 24; R3 |
| 7 | What does a call cost against C++26 (P4223R2's `function`, `task`)? | Answered | Per erased layer, a third to a sixth of the instructions with GCC (168 against `task`'s 526 to 586 and `function`'s 538 to 940, of which the heap is 195 and the allocator's erasure 188), and between a quarter and somewhat over a half with Clang (208 against 364 to 474 and 470 to 841). A typed error costs a `task` layer about 16,000. Results move twice per layer there and never here. The baselines' bodies are compiled, the slice's lowered by hand. | 27 to 32; R7 |
| 8 | Should `just` call a defaulted `set_value`, or construct and then complete? | Answered: it depends on inlined receivers | Built as a switch, with `then` customizing. Where outcomes meet and receivers are inlined it removes most of a chain's instructions (243 to 89 at depth 32 with GCC, 528 to 47 with Clang). With receivers stored it helps GCC and hurts Clang. With one outcome, or behind a `function`, it changes nothing. | 67, 68 |
| 9 | What does adapting a C++26 sender cost? | Answered for one sender | 9 to 35 instructions with GCC, 20 to 44 with Clang, at most one indirect branch and one move, and no allocation. The environment isn't forwarded. | 69 |
| 10 | What do arguments in place save (W-145)? | Answered, by a stand-in | 34 instructions a layer with GCC and 64 with Clang, and one of the key's two moves, with the interfaces' parameters taken by rvalue reference. A `function` constructed in place isn't built. | 3, 18, 46, 47 |
| 11 | How deep does the machine stack get under inline completion? | Answered | It doesn't deepen on the way out. On the way in it deepens by 112 bytes a layer with GCC (48 reduced), against a synchronous call's 80, and not at all with Clang, which makes each layer's call of the next a tail call. | 62 |
| 12 | Do P4014R2's examples work as bodies (W-151)? | Five built, the rest deferred | The retry loop (14.2), the backtracker (14.1), a compound result (12.10), the three sensors (13.1) and a stop request reaching a leaf (12.8) work. The others are deferred: they'd show completeness, which isn't in doubt (Ian). | 70 to 75 |
| 13 | Are the boundary extensions one paper (D4481) or several? | Open | Deferred until the slice existed, and not revisited since. | |

### Found while building it, and answered

| # | Question | Answer | Evidence |
|---|---|---|---|
| 14 | Who pushes the callee's frame? | The callee, and only what it keeps (agreed with Ian). A cache hit pushes nothing. | 4, 12, 13 |
| 15 | Is there one erased entry or two? | One, `submit`, which connects and starts (name agreed with Ian). | 10 |
| 16 | Must the caller call `destroy`? | Not for a body that's dead at completion. | 11 |
| 17 | What does a typed receiver hold, and must its child store it? | One pointer to its parent's operation, and no. | 22 to 24; R6 |
| 18 | Does the receiver's shape change the answer to 2? | No. All four designs gain alike. | 25 |
| 19 | Does the erased receiver need a destination table (`out`)? | Not with 4A. The record and the async stack are left. | R6 |
| 25 | What do inlined receivers do for long statically composed chains, and to build time? | They save 12% to 26% of a chain's instructions, more with depth, and cost GCC 9% to 14% of VARIANT's build time (one run each). | 64 |

### Found while building it, and open

Most important first.

| # | Question | What's known |
|---|---|---|
| 20 | Where do the other ~80 instructions and 3 indirect branches per erased layer go, and which can be removed? | Broken down (GCC): of a layer's 109 extra instructions, 31 are the argument, 24 the protocol's own steps, 23 the async stack's push and pop, 13 the entries of three more functions, 10 liveness flags and 8 construction (34 to 37). Removed, by three switches: the flags, the argument's second move and the descriptor's `submit`, which leave 111 instructions and 3 indirect branches a layer with GCC, 103 with receivers inlined, against the synchronous 59 and 1 (46 to 50). Not tried: the async stack's 23 and the protocol's 24, and whether the last two extra indirect branches can go (R8, R10). |
| 21 | Does the async stack belong in the erased receiver, or behind the record? | R6. Ian leans to behind the record, so that every receiver is exactly one pointer. |
| 22 | How should a failed push be reported, and who chooses? | Built, all passing the same probe: `set_error(exception_ptr)` from a throwing `push`; `set_error(stack_exhaustion)` from a throwing `push` (saves nothing); the same from a `push` that returns null (least code, 2 more instructions a layer); `abandon`, a fixed entry in every record that no algorithm sees, which is the mechanism a `set_fatal` would need (no code saved as built). The caller's choice is built: completions computed from the environment's frame allocator (51 to 54, 58). Not built: an `abandon` function shared by frames with trivial clean-up; `abandon` through `when_all`; a `function` that names its allocator; `write_env`. Open: which of these to propose. |
| 23 | Must a receiver that crosses the erasure fit in two registers? | An inference from one stall in Clang's code, which wasn't counted directly (15; R4). |
| 24 | How would an implementation inline receivers without undefined behaviour? | `container_of` here is formally undefined ("Receivers"). If it can't be resolved, inlining stays as it is in C++26: permitted, not required (Ian). |
| 26 | Why does crossing a firewall cost GCC about 32 instructions and Clang about 6? | Not established (20). With receivers inlined it's 43 for GCC, and for Clang the chain with firewalls is cheaper than the chain without. Part of GCC's is a load per level of the segment, which inlining removes without making the crossing cheaper (65). |
| 27 | Is CRTP the right form for the receiver base? | Its static hooks can't take the members' names ("Receivers"). No generated code depends on it. Ian leans to policies over a CRTP base, with the reservation that a policy-driven `return_handle` is a large change to something called senders and receivers. |
| 28 | Does the retpoline measurement change the choice of 4A? | With retpolines 4A takes 25% to 38% longer than 3A, which the ruling for 4A predates. A platform that pays for indirect calls could choose 3A under one ABI per platform, and a mixed form isn't built (59; R13). |
| 29 | Where does a fork's strand come from (W-141)? | `own_strand`, applied by hand at each `when_all` child with a slab size chosen by hand, works across three threads. Whether `when_all` does it, what a detached child gets and how big a first slab is aren't designed (74, 76). |
| 30 | What does `abandon` do at a `when_all`? | Nothing built: the other children would have to finish or be stopped first (51, 54). |
| 31 | Can guaranteed tail calls (Robert Leahy's tail returns) replace the returned handle across `function` (W-165)? | Built as TAIL mode with his GCC prototype. Everything passes with the same copies, moves and frames; the machine stack is flat both ways; a call costs a few instructions less, with the same indirect branches, so the floor stays two a layer; statically composed chains build up to six times faster than VARIANT's and make a fraction of the code. Getting there took static functions of their parts wherever something local would have crossed the tail call (78 to 84; R14). |

### About the bench, not the design

Findings 9 (in part), 14, 15, 17, 18, 22 and 26, and the note on pinning
the stack, explain measurements or correct earlier ones. They're kept
because the numbers above depend on them.

## Files

| File | What |
|---|---|
| `handle.hpp`, `payload.hpp`, `env.hpp`, `algos.hpp`, `sched.hpp` | `typed-handle/`'s protocol and algorithms, with receivers reduced to one pointer that a child needn't store ("Receivers", below) |
| `stack.hpp` | The async stack: `th::strand`, slabs with `push`, `top` and `pop_to`, and `get_frame_allocator` |
| `function.hpp` | The stand-in `function`, its generated entry point, `submit`, the continuation record and the four destination designs; `erase_handles` |
| `kv.hpp` | The bodies, the interfaces they're behind, the root |
| `stores.cpp` | The definitions behind the interfaces (the factories), compiled on their own |
| `sync.hpp` | The synchronous yardstick: the same bodies as plain virtual functions |
| `scenarios.hpp` | The workloads, as one X-macro shared by the checks and the bench |
| `checks.cpp` | Every scenario's outcome, copies and moves, frame storage and heap allocations |
| `bench.cpp`, `cg.sh`, `time.sh` | Instructions and indirect branches under Callgrind; nanoseconds per call |
| `c26.hpp`, `c26_stores.cpp` | The C++26 baselines: the spine as coroutines returning `task` (`tk`), and behind P4223R2's `function` over composed senders (`fn`), with frames from `std::allocator` or from the async stack (`C26_ALLOC`, four builds: see 28) |
| `c26_scenarios.hpp`, `bench_c26.cpp`, `bench.hpp` | The baselines' workloads, and their scenarios for the bench, in a translation unit of their own |
| `checks_c26.cpp` | The baselines' outcomes, copies and moves, frame storage and heap allocations; `checks_c26 fail` shows what a failed frame allocation does |
| `checks_fail.cpp` | With `SLICE_PUSH_THROWS`: each of a call's pushes made to fail in turn, and what the caller sees |
| `sync_stores.inc`, `sync_size.cpp`, `sync_size.sh` | The yardstick's definitions, and their object size with calls that may throw, `noexcept` calls and exceptions off |
| `figures/` | The README's figures |
| `build_time.cpp`, `build_time.sh` | What `erase_handles` does to build time, and a statically composed chain for 64 and 67 |
| `checks_policy.cpp` | With `SLICE_PUSH_POLICY`: the same call from roots whose frame allocators grow, report, or end the program |
| `stack_depth.cpp` | Machine stack depth on the way into and out of a call |
| `adapt.hpp`, `adapt_bench.cpp`, `adapt.sh` | A C++26 sender through the generic adaptor, beside the same work composed natively |
| `fork.hpp` | `own_strand`: a fork's own async stack |
| `extra.hpp`, `checks_extra.cpp` | Three of P4014R2's examples as bodies, a leaf that completes from a queue and honours a stop request, and the checks of threads, forks and stop requests |

## The design

### `function`

```cpp
fetch_fn pass_store::fetch(str key) const {
    return fetch_fn(*this, std::move(key), [](const pass_store& self, str& key) noexcept {
        return body<pass_fetch_op, fetch_sigs>(self.inner, &key);
    });
}
```

`function<Sigs, Args...>` holds a pointer to the object, the curried
arguments and a pointer to a static descriptor generated from the
factory's type. The descriptor has one entry point,
`submit(obj, args, k, sp)`, where `k` is the caller's continuation record
and `sp` the async stack. It invokes the factory, then connects and starts the
sender it returns, in one call. The factory must be stateless and
`noexcept`, and it borrows the curried arguments, which stay in the
caller's `function` until the call has completed.

Connecting an lvalue `function` borrows it. A body does this: the awaited
call's `function` is a temporary that lives to the end of the
full-expression. Connecting an rvalue moves it into the operation. The
root and the statically composed algorithms do this. Connecting does
nothing else: the call happens at `start`.

**The callee decides what outlives the call.** It runs on the machine
stack and pushes on the async stack only what it keeps:

- A body that completes before it has to wait pushes nothing: a cache
  hit, a leaf that answers inline.
- A body that waits pushes itself, with what must survive the wait.
- A sender that isn't a hand-lowered body is pushed whole. If its
  operation owns something, it's pushed inside a wrapper that destroys it
  on the way to completing.

This is the settled rule that a handle-aware operation needn't outlive
`start`, and that whatever it keeps, `start` pushes on the async stack.
The caller notes the async stack's top before the call and pops back to it
when the callee completes, before its own code runs (release at
completion). It never learns what was pushed. So the callee's state must
be dead by then. A hand-lowered body says that it is
(`dead_at_completion`), because it has destroyed everything it owns by
the time it completes.

The name is stdexec's. Eric Niebler's `submit`
([954159ad](https://github.com/NVIDIA/stdexec/commit/954159ad82386b3564ea4125d9f4b7a68ccb912c),
[#1519](https://github.com/NVIDIA/stdexec/pull/1519), April 2025; `__submit`
in `__submit.hpp`) fuses `connect` and `start` for any statically typed
sender. A sender customizes it, and its return type says what must outlive
the call: nothing (`void`, as for `just`), or an object the caller keeps.
The slice's `submit` is the same idea at `function`'s erasure, with two
differences. The callee says what it keeps by pushing it, since the caller
can't know its type. And the call returns a handle to run next, as `start`
does in this protocol.

### The record and the destinations

The record is one pointer to a static table, with one resume function per
declared completion signature, in `Sigs`' order, and the stop token's query.
The async stack isn't in the table: it is passed to the callee, which keeps it
in its receiver. Where each completion's payload goes is what `SLICE_DEST`
varies:

| Build | `kv-dest` row | The callee finds a payload's destination by | Filled |
|---|---|---|---|
| `CHAIN` | 4A | calling the table's destination function, which asks the caller's receiver then | never: asked when needed |
| `ONCE` | 4A, same ABI | calling the same function, which loads a pointer | at `start`, for every payload signature |
| `RECORD` | 3A | loading a pointer in the record | at `start` |
| `OUT` | 2A (5A's erased half) | loading a pointer from a table passed beside the record | at `start` |

In statically composed code every build uses the member template,
`destination<Sig>()`, which is the half of 5A they all share. A chain of
erased pass-through layers chains `CHAIN`'s calls, one per layer.

### Receivers

A typed receiver is the pointer to its parent's operation and nothing
else. It derives from `operation_handle<R, Op>`, which holds the `Op*` and
provides the receiver's members, `complete<Sig>()`, `destination<Sig>()`
and `get_env()`. `R` writes private static functions of `Op&`:
`resume<Sig>`, `destination_for<Sig>` and `env_for`. The static hooks can't
take the members' names, because a static `destination<Sig>` in `R` would
hide the base's member. The root's receiver was the only one holding more
(the async stack), which is now in the root's state.

Where the child's place in `Op` is fixed, `R` also writes
`parent_of(child)`, which finds `Op` from the child's address, and the base
turns that into P3986R1's `make_receiver_for`. `TH_INLINE_RECEIVERS`
decides, per build, whether an operation stores such a receiver or holds
an empty `inlined_receiver` that makes it again from the operation's own
address whenever it's used. The member's type is `receiver_member_t<R,
Self>`. Every typed receiver on the measured paths can be inlined: a
body's `await_rcvr` (its awaited call's), and every algorithm's. Three
kinds can't:

- the erased receivers (`fn_receiver`, `erased_receiver`): the caller's
  record isn't at a fixed offset from the callee's operation;
- the roots: their state doesn't contain the operation;
- `erase_boundary`'s: it's held by a base of the operation, not by the
  operation the parent knows.

The offset is computed against a stand-in address (`container_of`), as
`offsetof` was classically implemented: formally undefined, and folded to
a constant. `offsetof` itself can't name a child that is a base class or
sits in a slot, as several of these do. In debug builds each inlined
receiver checks, when it's constructed, that the parent it computes is the
one its child was connected to.

### The bodies

Each body is an operation state written as a compiler would lower its
direct-style source, given in `kv.hpp` beside it. The rules:

- An awaited call's `function` lives to the end of the full-expression,
  and its operation is destroyed when it completes.
- A returned local is constructed at the caller's destination, whose
  address is asked for once, when the local comes into existence.
- `co_return co_await f(...)` passes the callee's completions through.
- A `catch` for a typed error gives that error storage of the frame's own.
- A body may move from its parameters. They live in the caller's
  `function`.
- A body runs on the machine stack until it has to wait, and only then
  pushes a frame: itself, holding what survives the wait.

| Body | Shape |
|---|---|
| `mem_store` | The leaf: `get` (an optional, never fails) and `fetch` (a string, or `not_found`), inline or from an event loop |
| `cache::get` | Hit: answers. Miss: awaits the backing store, reads the value, which is already at the caller's destination, inserts a copy, returns it |
| `with_default::get_or` | `try { co_return co_await fetch(key); } catch (not_found) { co_return fallback; }`: the value passes through, the error is filtered |
| `or_else` | The same, as `upon_error` composed statically above an erased `fetch` |
| `two_tier::fetch` | Falls back to a second backend on `not_found`: the first call's error is filtered, everything else passes through |
| `two_tier::get` | Falls back on an empty answer: a middle that filters a value |
| `pass_store` | `co_return co_await inner->fetch(std::move(key))`, in chains of 1, 2, 4, 8 and 40 (deeper than the root's 4 KiB of async stack) |
| `mem5_store`, `pass5_store` | A leaf with five completions (a value, three typed errors, stopped), under two pass-through layers |
| `pinned_default` | `get_or` for a type whose move constructor is deleted |
| `generic_src` | A `function` whose factory returns a composed sender, `then(just(str), id)`, not a hand-lowered body: its operation owns a string, so it goes through the destroying wrapper |

## Building

`cmake --workflow --preset gcc-debug` builds and runs everything with the
rest of the repository. `ctest -R '^slice\.'` runs just these, 105 tests
(and 14 more in TAIL mode where the compiler has tail returns: 78):
the checks in all 32 configurations (four modes by four destination
designs, with receivers stored or inlined); the checks and `checks_fail`
in each build that reports a failed push, allocates in `connect` or lets
the caller choose, with `checks_policy`; the checks with each reduction
and with all three; the checks with the defaulted completion function;
`checks_extra` and `adapt_bench`; the C++26 baselines' checks in each of
their four builds; `stack_depth`; a short run of every bench scenario; and
the build-time chain at depth 16.

By hand, with `$STDEXEC` stdexec's `include` directory at
[5afe072](https://github.com/NVIDIA/stdexec/commit/5afe072bc89627cf5e0b960ee588ee28259fca33):

```sh
g++ -std=c++23 -O1 -fsanitize=address,undefined -DSLICE_COUNT -isystem "$STDEXEC" \
  -DTH_MODE=3 -DSLICE_DEST=0 -DTH_INLINE_RECEIVERS=1 checks.cpp stores.cpp -o checks && ./checks
./cg.sh g++ 1000; ./cg.sh clang++ 1000      # STDEXEC defaults to a preset's copy
CONFIGS="3:0:0 3:0:1" ./cg.sh g++ 1000       # TH_MODE:SLICE_DEST:TH_INLINE_RECEIVERS
./time.sh g++ 500000; ./build_time.sh g++
C26_ALLOC=1 SCENARIOS="tk_pass8_value fn_pass8_value" CONFIGS=3:0 ./cg.sh g++ 1000
g++ -std=c++23 -O1 -DSLICE_COUNT -DTH_MODE=3 -DC26_ALLOC=0 -isystem "$STDEXEC" \
  checks_c26.cpp stores.cpp c26_stores.cpp -o checks_c26 && ./checks_c26 && ./checks_c26 fail
g++ -std=c++23 -O1 -DSLICE_COUNT -DTH_MODE=3 -DSLICE_PUSH_THROWS -isystem "$STDEXEC" \
  checks_fail.cpp stores.cpp -o checks_fail && ./checks_fail
./sync_size.sh g++; ./sync_size.sh clang++
DEFS="-DSLICE_DIRECT_ENTRY -DSLICE_ARGS_BY_REF -DSLICE_NO_LIVE_FLAGS" CONFIGS=3:0:1 \
  SCENARIOS="pass1_value pass8_value" ./cg.sh g++ 1000
DEFS="-DTH_INLINE_RECEIVERS=1 -DTH_SET_VALUE_CPO=1" MODES=3 FIREWALLS=0 ./build_time.sh g++
./adapt.sh g++
g++ -std=c++23 -O1 -g -fsanitize=thread -DTH_MODE=3 -DSTORES_NO_YARD -isystem "$STDEXEC" \
  checks_extra.cpp stores.cpp -o checks_extra && ./checks_extra
# TAIL (78 to 84), with $GCC_TR the g++ of Robert Leahy's GCC commit:
CONFIGS="3:0 4:0 3:0:1 4:0:1 3:2 4:2" ./cg.sh "$GCC_TR" 1000
DEFS="-DSLICE_NO_LIVE_FLAGS -DSLICE_ARGS_BY_REF -DSLICE_DIRECT_ENTRY" CONFIGS="3:0 4:0" ./cg.sh "$GCC_TR" 1000
CONFIGS="3:0 4:0" ./time.sh "$GCC_TR"; MODES="3 4" FIREWALLS=0 ./build_time.sh "$GCC_TR"
"$GCC_TR" -std=c++23 -O2 -DTH_MODE=4 -DSLICE_STACK_DEPTH -isystem "$STDEXEC" \
  stack_depth.cpp stores.cpp -o stack_depth && ./stack_depth
```

The build switches, each off by default, so that the default build's
counts are the ones above:

| Switch | What it does | Findings |
|---|---|---|
| `SLICE_NO_LIVE_FLAGS`, `SLICE_ARGS_BY_REF`, `SLICE_DIRECT_ENTRY` | The three reductions of a layer | 46 to 50 |
| `SLICE_OVERFLOW_SLOT` | A completion nothing sends | 38 |
| `SLICE_PUSH_THROWS` | A failed push is `set_error(exception_ptr)` | 41 to 44 |
| … with `SLICE_PUSH_FAILURE_TYPED` | … or `set_error(stack_exhaustion)` | 52 |
| … with `SLICE_PUSH_POLICY` | The caller chooses whether a failure is reported | 58 |
| … with `SLICE_ALLOC_CONNECT=1` or `2` | Frames allocated in `connect` | 55 to 57 |
| `SLICE_PUSH_RETURNS` | `push` returns null | 53 |
| `SLICE_PUSH_ABANDON` | A failed push abandons the call | 54 |
| `TH_SET_VALUE_CPO=1` | The defaulted completion function | 67, 68 |
| `SLICE_STACK_DEPTH` | For `stack_depth.cpp` | 62 |
| `TH_MODE=4` | TAIL: deliveries are guaranteed tail calls (needs Robert Leahy's GCC; the default build only) | 78 to 84 |

Measured with GCC 13.3 and Clang 18.1, libstdc++, at `-O2 -DNDEBUG`,
statically linked, on x86-64. The callees are in their own translation
unit, built without LTO. In the `gcc-debug` preset the checks run under
ASan and UBSan, and all 105 tests pass. `checks_extra` also runs clean
under GCC's ThreadSanitizer, built without `SLICE_COUNT`. Clang ran the
checks in TYPED and VARIANT, receivers stored and inlined, the baselines'
checks, `checks_fail` in every build that has one, `checks_policy`,
`checks_extra`, `adapt_bench`, and the checks with the reductions and with
the defaulted completion function, all without sanitizers, because the
sandbox lacks their runtimes. Both compilers build
everything with `-Wall -Wextra -Wpedantic` and no warnings.

The slice moved from stdexec 30acdb0 to 5afe072, an ancestor of it, when
the baselines arrived: at 30acdb0 a `function` that names a query doesn't
compile under `let_value` (it does again at 81ade91b). Every count of the
slice's is the same against either, in all 75 scenarios with receivers
stored and inlined, with both compilers. The build times (19) were
measured at 30acdb0 and not again.

## Observed

Instructions and indirect branches are counted by Callgrind, per call.
`bench` builds its stores once and then calls the scenario N times, so a
run's total is a fixed cost (startup, building the stores, exit) plus N
times the cost of a call. `cg.sh` runs each scenario with N = 1000 and N =
3000 and divides the difference by 2000, which cancels the fixed cost.
Indirect branches are Callgrind's `Bi` (`--branch-sim=yes`): calls and
jumps through a register or memory, executed rather than mispredicted.
Returns aren't counted. Each cell is GCC (Clang), written
instructions/indirect branches.

Each asynchronous call includes its root. `run_slice` puts an async stack on the
machine stack, connects and starts the sender, drains the event loop and
records the completion. Over `just(7)` that costs 44 instructions (23 with
Clang) and one indirect branch. The indirect branch is the bench's own call
of the scenario through a function pointer, which the synchronous
scenarios make too. The root's instructions they don't have.

`bench`'s `main` pins where the stack sits within its page before it does
anything else. Without that, the counts moved by up to 18 instructions per
call with the length of the binary's path or of the environment, all in
glibc's `memcmp` comparing keys that are on the machine stack. The
indirect-branch counts didn't move. With the stack pinned, every count is
the same across twelve combinations of path length and environment size,
with both compilers.

### Correctness, moves and storage

1. **Every scenario completes correctly in every configuration,**
   including an immovable value through a filtering middle (`pinned_*`)
   in all four destination designs. A two-tier miss, a deferred leaf, a
   five-way completion, a composed sender and a 40-layer chain all leave
   the async stack empty.
2. **Results never move across a `function`.** A value is copied once,
   at the leaf, from the store into the caller's destination, then
   reaches the root through any number of layers without a move. That
   holds in `pass8_value`, `tier_secondary` and `get_or_value`, and on
   `get_or`'s error path the fallback is moved once, into place.
   (`get_or`'s value counts also include its fallback argument, which
   moves twice on the way in, like the key.) The
   synchronous versions move once where a value is returned from
   something that isn't the return object (`get_or`, `tier_primary`,
   `get_miss`: 1 value move each).
3. **Arguments move one more time per call than synchronously.** Each
   erased call moves its key twice: once into the callee's parameter, and
   once from the parameter into the `function`. The synchronous call moves
   it once (`pass8`: 18 key moves against 8, the root's owning `connect`
   included). The extra move is P4223's constructor: the interface's
   parameters are the virtual function's, and the `function` it returns
   must keep them.
4. **No heap allocation, except past the first slab.** Every frame is on
   the root's 4 KiB of async stack: 0 `operator new` calls and 0 slabs, except in
   `pass40_value`, which needs 5,120 B and allocates one slab per call.
   Slabs are freed when they empty, and not cached. Frame storage, the
   async stack's high-water mark:

   | | CHAIN | ONCE | RECORD | OUT |
   |---|---|---|---|---|
   | `get_hit` | 0 B | 0 B | 0 B | 0 B |
   | `get_miss` | 136 | 144 | 144 | 152 |
   | `get_or_error` | 144 | 160 | 160 | 168 |
   | `tier_secondary` | 232 | 264 | 264 | 272 |
   | `pass1_value` | 128 | 144 | 144 | 152 |
   | `pass8_value` | 1,024 | 1,152 | 1,152 | 1,216 |
   | `five_value` | 256 | 336 | 336 | 352 |
   | `generic_then` | 104 | 104 | 104 | 112 |

   A cache hit and every inline leaf push nothing, and each pass-through
   layer pushes 128 B for its wait. When the caller pushed each callee's
   whole operation (before c, below), a hit pushed 136 B and
   `pass8_value` 1,080 B. `ONCE` and `RECORD` add one pointer per payload signature per
   call, and `OUT` adds the table's pointer too.

### TYPED and VARIANT

5. **TYPED and VARIANT compile to the same code here.** Every scenario
   has identical instruction and indirect-branch counts in both modes, with
   both compilers. Every place where outcomes meet in these bodies is at
   a `function`: a leaf completes into the erased record, and a body's
   branch joins a typed completion with an erased start. The choice between
   the two modes shows only in statically composed code (as `typed-handle/`
   measured) and in build time (19 below).

### Destinations: W-163

VARIANT:

| Scenario | Sync | CHAIN | ONCE | RECORD | OUT |
|---|---|---|---|---|---|
| `get_hit` | 225/4 (205/4) | 384/7 (382/9) | 386/7 (383/9) | 383/6 (375/8) | 380/6 (377/8) |
| `get_miss` | 352/6 (296/6) | 668/13 (692/16) | 671/13 (694/16) | 655/10 (657/13) | 654/10 (662/13) |
| `get_or_value` | 308/5 (295/7) | 634/11 (676/17) | 645/11 (684/17) | 645/9 (673/15) | 636/9 (683/15) |
| `get_or_error` | 234/3 (225/5) | 589/9 (637/16) | 604/10 (648/17) | 598/7 (633/14) | 589/7 (643/14) |
| `or_else_error` | – | 331/5 (438/10) | 335/5 (440/10) | 328/4 (434/9) | 330/4 (437/9) |
| `tier_secondary` | 455/9 (438/10) | 834/18 (933/23) | 863/20 (957/25) | 828/15 (930/20) | 836/15 (941/20) |
| `tier_get_secondary` | 456/9 (442/10) | 869/20 (961/25) | 877/20 (969/25) | 856/16 (906/21) | 854/16 (915/21) |
| `pass1_value` | 265/5 (259/6) | 541/11 (603/15) | 557/12 (617/16) | 537/9 (601/13) | 544/9 (611/13) |
| `pass2_value` | 324/6 (320/8) | 709/15 (811/21) | 738/17 (837/23) | 705/12 (811/18) | 717/12 (828/18) |
| `pass4_value` | 442/8 (442/12) | 1045/23 (1227/33) | 1100/27 (1277/37) | 1041/18 (1231/28) | 1063/18 (1262/28) |
| `pass8_value` | 678/12 (686/20) | 1717/39 (2059/57) | 1824/47 (2157/65) | 1713/30 (2071/48) | 1755/30 (2130/48) |
| `pass8_error` | 595/10 (608/18) | 1633/37 (1979/55) | 1740/45 (2077/63) | 1629/28 (1991/46) | 1671/28 (2050/46) |
| `five_value` | – | 713/15 (789/21) | 777/21 (845/27) | 723/12 (799/18) | 732/12 (815/18) |
| `five_timeout` | – | 714/14 (733/20) | 778/20 (789/26) | 732/11 (744/17) | 735/11 (760/17) |
| `pinned_error` | – | 388/7 (432/12) | 403/8 (444/13) | 377/5 (416/10) | 376/5 (425/10) |
| `generic_then` | – | 280/4 (263/8) | 283/4 (263/8) | 277/3 (258/7) | 281/3 (263/7) |

Nanoseconds per call (GCC / Clang), the best of seven runs of 500,000, on
a shared two-core VM, so differences under about 10% aren't findings.
Each column is the better of two runs:

| Scenario | Sync | CHAIN | ONCE | RECORD | OUT |
|---|---|---|---|---|---|
| `get_hit` | 15 / 14 | 28 / 28 | 29 / 28 | 31 / 28 | 29 / 28 |
| `get_miss` | 25 / 18 | 48 / 50 | 47 / 49 | 49 / 47 | 50 / 52 |
| `get_or_error` | 18 / 23 | 48 / 49 | 48 / 50 | 46 / 48 | 48 / 50 |
| `tier_secondary` | 34 / 49 | 69 / 81 | 70 / 82 | 69 / 81 | 70 / 82 |
| `pass1_value` | 18 / 20 | 41 / 40 | 41 / 40 | 40 / 40 | 42 / 41 |
| `pass8_value` | 41 / 46 | 147 / 141 | 149 / 132 | 138 / 138 | 146 / 145 |
| `five_value` | – / – | 57 / 53 | 56 / 56 | 56 / 52 | 56 / 55 |

6. **4A as `kv-dest` built it (CHAIN) is within noise of the pointer
   tables.** Its instructions are between 5% fewer and 3% more than
   `RECORD`'s and `OUT`'s in every scenario with GCC, and between 5% fewer
   and 6% more with Clang (the 6% is `get_miss_absent`, 610 against
   `RECORD`'s 575). In `pass8_value` it costs 1,717 against 1,713 and 1,755
   with GCC, and 2,059 against 2,071 and 2,130 with Clang. It costs one
   more indirect branch per erased layer a payload crosses: 39 against 30
   at depth 8. No timing separates it from `RECORD`.
7. **Resolving once, up front, is worse than chaining, not better.**
   `ONCE` costs at least as many instructions as `CHAIN` in every scenario,
   with both compilers, and more indirect branches wherever there's more
   than one completion (`pass8_value` 1,824/47; `five_value` 777/21
   against 713/15). It answers every payload signature's lookup at `start`
   through the same table of functions, so it pays a call for completions
   that don't happen. With five completions, that's four lookups to save
   one.
8. **The pointer tables pay at `start` too, but only loads and stores.**
   `RECORD` and `OUT` fill a pointer per payload signature at every call.
   With five completions they cost 10 to 26 instructions more than `CHAIN`
   (`five_value`), and they save one indirect branch per call. In
   instructions, `OUT` and `RECORD` are indistinguishable.
9. **No timing separates the four designs.** Clang's `OUT` build used to
   take about 25% longer than the others at depth 8, with nearly the
   same instruction count. The cause was in the prototype, not the
   design (14 and 15 below).

### How the frames got here, and W-161

The slice started with the caller pushing the callee's whole operation, at
`connect` or at `start` (`SLICE_ALLOC`, for W-161). It then went through
three changes, measured one at a time. VARIANT, `CHAIN`:

| Scenario | Whole operation, pushed at `connect` | … at `start` | … without `destroy` (b) | Callee pushes what it keeps (c) | … with its lambdas inlined (d) |
|---|---|---|---|---|---|
| `get_hit` | 436/9 (445/11) | 431/8 (422/10) | 416/7 (408/9) | 384/7 (396/9) | 384/7 (382/9) |
| `get_miss` | 729/16 (757/19) | 719/14 (731/17) | 704/13 (717/16) | 668/13 (724/16) | 668/13 (692/16) |
| `get_or_error` | 671/12 (733/19) | 663/10 (686/17) | 648/9 (672/16) | 589/9 (674/16) | 589/9 (637/16) |
| `tier_secondary` | 966/22 (1092/27) | 953/19 (1021/24) | 934/18 (1002/23) | 834/18 (982/23) | 834/18 (933/23) |
| `pass1_value` | 633/14 (702/18) | 623/12 (657/16) | 608/11 (643/15) | 541/11 (634/15) | 541/11 (603/15) |
| `pass8_value` | 2173/56 (2564/74) | 2121/47 (2379/65) | 2001/39 (2267/57) | 1717/39 (2181/57) | 1717/39 (2059/57) |
| `five_value` | 849/20 (957/26) | 838/17 (894/23) | 808/15 (866/21) | 713/15 (829/21) | 713/15 (789/21) |
| `pinned_error` | 474/10 (542/15) | 467/8 (497/13) | 452/7 (483/12) | 388/7 (445/12) | 388/7 (432/12) |

10. **Allocating at `start` saved one indirect call per erased call,**
    while the caller still pushed the whole operation. `connect` and
    `start` folded into one entry, saving 3 to 8 instructions per call with
    GCC and 20 to 24 with Clang. No allocation fails here, so nothing
    measured an allocation failure becoming a completion.
11. **Skipping `destroy` for bodies dead at completion (b) saved about 15
    instructions and one indirect branch per call into a body.** A body's
    type has a non-trivial destructor, but at completion nothing in it is
    alive.
12. **Callee-pushed frames (c) saved GCC another 14% at depth 8.** The
    push and pop vanish for paths that keep nothing, and so does the size
    the caller read from the descriptor. The indirect branches didn't
    change, since b already made one entry call and no `destroy`. With
    Clang, c saved only 4%, and `get_miss` got 7 instructions dearer,
    because of the artifact d removed.
13. **Callee-pushed frames make W-161's answer structural.** The callee
    can push only what it keeps if `connect` does nothing and `start`
    makes the call. Allocating at `connect` would need the whole operation
    pushed by the caller, and a `destroy` for an operation never started.
    So `SLICE_ALLOC` is gone.
14. **Clang hadn't inlined the lambdas that forward the curried arguments
    (d).** `fn_gen::submit` and `body_sender::submit` spread the arguments
    with `std::apply`. GCC inlined its lambdas, but Clang left them out of
    line, so the receiver crossed a real call through memory. Expanding
    them in place, forced inline, changes nothing with GCC (every count is
    identical). With Clang it saves about 13 instructions per erased call
    that forwards arguments: 122 on `pass8_value`, and 1 on `generic_then`,
    whose factory has none. With it, c's saving with Clang is 9% at depth
    8.
15. **The same artifact made Clang's `OUT` slow, through a store-forwarding
    stall.** `OUT`'s receiver is three pointers (`k`, `out`, `sp`), 24 bytes,
    so it doesn't fit in two registers. Clang stored its fields with two
    8-byte stores, called the out-of-line lambda, and the lambda reloaded
    them with one 16-byte `movups`. A load that spans two earlier stores
    can't be forwarded from the store buffer, so it waits for them to
    reach the cache: roughly 10 to 15 cycles, once per erased call. Three
    tests, at `pass8_value`:
    - Padding `CHAIN`'s and `RECORD`'s receivers to three pointers made
      them as slow as `OUT` (147 to 191 ns, and 148 to 189).
    - Varying the pinned stack offset (six values) and the code's
      alignment and link order left `OUT` slow every time.
    - Inlining the lambdas (d) brought `OUT` to 146 ns, level with the
      others.

    The VM exposes no hardware counters, so the stall is inferred from the
    instructions and these three tests, not counted.

### Against the synchronous call

16. **The asynchronous calls cost 1.7 to 2.7 times the synchronous ones'
    instructions with GCC (1.9 to 3.3 with Clang), and 1.7 to 3.6 times
    their time.** Per erased pass-through layer (`pass8_value` less
    `pass1_value`, over 7), GCC spends 168 instructions and 4 indirect
    branches against the synchronous 59 and 1. Clang spends 208 and 6
    against 61 and 2.
17. **The protocol makes four indirect branches per layer, with either
    compiler.** They are the virtual call (which the synchronous call makes
    too), `submit`, `CHAIN`'s destination lookup, and the resume function.
    Clang's two more are string moves. For a short string, Clang compiles
    `std::string`'s move constructor into a call to `memcpy`, while GCC
    copies the 16-byte inline buffer directly. In a statically linked
    glibc, `memcpy` is an IFUNC reached through a PLT stub, `jmp *GOT`,
    which is an indirect branch. A layer moves the key twice, hence two.
    The synchronous version shows the same difference: Clang 2 indirect
    branches per layer, GCC 1.
18. **The argument's extra cost is real but smaller than first reported.**
    Each erased call moves its key one more time than the synchronous call
    (3 above). Attributing Callgrind's counts to source lines, which is
    only approximate under inlining, puts about 63 instructions per layer
    in `std::string` against 32 synchronously, so about 30 of the 109
    extra (GCC). The first version of this README put "about half" of
    each layer in the argument. That came from a per-function breakdown
    of the first design, which counted every string operation, the one
    the synchronous call also makes included.

19. **VARIANT's build time grows much faster than its depth. A firewall
    every 8 levels brings it back to TYPED's or below.** Without one, a
    VARIANT chain takes 1.0, 1.7, 6.1 and 74 s at depths 8, 16, 32 and 64
    with GCC (1.1, 1.8, 5.9, 42 with Clang). TYPED takes 1.1 to 5.7 s
    (1.0 to 6.8). With `erase_handles` every 8 levels, VARIANT at depth
    64 takes 4.7 s with GCC and 6.6 s with Clang.
20. **The firewall costs one indirect branch per crossing.** It also
    costs some instructions: 29% with GCC (672 to 867 at depth 64), 3%
    with Clang (1,263 to 1,300). Even so, it stays well below TYPED,
    which makes an indirect call at every level (1,903/63 and
    1,347/64). A firewall every 4 levels saves little more build time
    than one every 8, and costs more instructions. Each crossing costs
    about 32 instructions with GCC and 6 with Clang (depth 32, every 8
    levels: 329 to 456, against 623 to 648). The levels themselves don't
    get dearer: each costs about 9.5 instructions with GCC whether or not
    it's behind a firewall, and the chain between two firewalls becomes
    one out-of-line function. GCC's extra cost is in running the erased
    handle and entering that function. Why it's larger than Clang's isn't
    established: both save the same three registers on entry, and GCC's
    segment functions are bigger (319 instructions against 57) mostly
    because GCC inlines each level's throwing path.

### The workload that doesn't apply

21. **The entry's signature is fixed, whatever the function's arity.**
    The hand-off's "one more parameter than `get_or`" workload tested
    register pressure in an entry that took the arguments themselves.
    Here the curried arguments reach the callee through the `function`,
    as one pointer to their tuple. `submit` takes four arguments, five in
    `OUT`.

### Receivers: one pointer, and inlined

Counted against the tip before this change (286574e), built and counted
in the same run, VARIANT.

22. **Making the hooks static changed no layer's code.** With receivers
    stored, every scenario's count is within 2 instructions of 286574e's,
    with both compilers and in all four designs, and every indirect-branch
    count is identical. The difference is the same at depth 1 and depth
    40 (Clang: +2 in both), so it isn't in the layers. The root changed
    (its async stack moved into its state), which is the likely source; that
    isn't confirmed.
23. **Inlining takes 8 bytes per stored receiver out of the frames.** Each
    waiting body stops storing its awaited call's `await_rcvr`, 8 B of a
    pass-through layer's 128 (6%). Frame storage, stored → inlined:

    | | CHAIN | ONCE | RECORD | OUT |
    |---|---|---|---|---|
    | `get_miss` | 136 → 128 B | 144 → 136 | 144 → 136 | 152 → 144 |
    | `tier_secondary` | 232 → 216 | 264 → 248 | 264 → 248 | 272 → 256 |
    | `pass8_value` | 1,024 → 960 | 1,152 → 1,088 | 1,152 → 1,088 | 1,216 → 1,152 |
    | `pass40_value` | 5,120 → 4,800 | 5,760 → 5,440 | 5,760 → 5,440 | 6,080 → 5,760 |
    | `five_value` | 256 → 240 | 336 → 320 | 336 → 320 | 352 → 336 |
    | `generic_then` | 104 → 88 | 104 → 88 | 104 → 88 | 112 → 96 |

    `generic_then` saves two receivers: the wrapper's and `then`'s.
24. **It also saves 2 to 5 instructions per layer, and no indirect
    branches.** Per erased pass-through layer (`pass8_value` less
    `pass1_value`, over 7), stored → inlined: GCC `CHAIN` 168 → 164,
    `ONCE` 181 → 176, `RECORD` 168 → 165, `OUT` 173 → 170; Clang 208 →
    205, 220 → 216, 210 → 208, 217 → 215. Instructions, stored → inlined,
    GCC (Clang):

    | | CHAIN | ONCE | RECORD | OUT |
    |---|---|---|---|---|
    | `get_miss` | 668 → 664 (694 → 691) | 670 → 667 (696 → 694) | 655 → 652 (659 → 657) | 653 → 650 (664 → 662) |
    | `tier_secondary` | 834 → 829 (935 → 930) | 863 → 856 (959 → 953) | 828 → 824 (932 → 929) | 836 → 832 (943 → 940) |
    | `pass1_value` | 541 → 537 (605 → 602) | 557 → 552 (619 → 615) | 537 → 534 (603 → 601) | 544 → 541 (613 → 611) |
    | `pass8_value` | 1717 → 1685 (2061 → 2037) | 1824 → 1784 (2159 → 2127) | 1713 → 1689 (2073 → 2057) | 1755 → 1731 (2132 → 2116) |
    | `pass40_value` | 7461 → 7301 (9085 → 8962) | 7984 → 7802 (9567 → 9422) | 7457 → 7355 (9161 → 9096) | 7679 → 7541 (9462 → 9361) |
    | `five_value` | 713 → 705 (791 → 785) | 775 → 761 (847 → 835) | 721 → 715 (801 → 797) | 730 → 724 (817 → 813) |
    | `generic_then` | 281 → 279 (264 → 263) | 282 → 280 (265 → 264) | 278 → 275 (260 → 258) | 280 → 277 (264 → 261) |

25. **Finding 6 stands.** `CHAIN` gains about one instruction per layer
    more than the pointer tables. At depth 8 it costs 1,685 against
    `RECORD`'s 1,689 and `OUT`'s 1,731 with GCC (was 1,717, 1,713,
    1,755), and 2,037 against 2,057 and 2,116 with Clang, still one more
    indirect branch per layer. That `CHAIN` gains more is likely because its
    destination function reaches the caller's operation through the
    receiver at every layer, a load inlining removes, where the pointer
    tables do that once, at `start` (inference). The larger gain expected
    for chains, offsets composing into one constant, needs a chain the
    compiler can see through. Across `function`s each layer is behind
    indirect calls, so each saves only its own load. The bench's only
    statically composed chain is `generic_then`'s two levels.
26. **No timing separates any of this.** In the same run, 286574e and this
    change with receivers stored, whose layers compile to the same code,
    differed by up to 38% in a scenario (`or_else_value`, Clang, the better
    of two runs of each), and the synchronous scenarios, whose code didn't
    change at all, by up to 27%. Inlining's effect is 2 to 3% of the
    instructions. The VM was noisier than for 9 above.

### Against C++26

The same spine twice more, with what C++26 and P4223R2 offer today
(`c26.hpp`), in the same binary. Each baseline answers a different
question:

- **`task`** is the only way to compile the slice's source today. Every
  function is a coroutine returning stdexec's `std::execution::task`,
  written as the direct-style code the slice's bodies are lowered from,
  with an inline start scheduler. A typed error leaves with
  `co_yield with_error(not_found{})`. It says what that source costs now.
- **`function`** is the erased interface as P4223R2 has it. Every function
  returns stdexec's `exec::function`, and its body is composed from sender
  algorithms as the paper's examples are. A pass-through layer's factory
  returns the inner `function`. It says what the interface costs now, over
  a different kind of body.

Each is built with frames from `std::allocator` ("heap": one `operator new`
per call) and from the slice's async stack as an allocator ("stack").
`task` on the async stack is an idealized case, not one a program could
rely on: a coroutine's frames nest only because every await in the bench
completes inline. It's there to separate what `malloc` costs, which
another allocator would change, from what `task` costs.

Their root is a C++26 receiver that records which completion arrived. It
costs 7 instructions with GCC and 53 with Clang over `just(7)`, against
the slice's 44 and 23, and it doesn't keep the value.

![Instructions per erased pass-through layer](figures/layer-instructions.svg)

Instructions/indirect branches per call, GCC (Clang). The slice's columns
are VARIANT, `CHAIN`, receivers stored:

| Scenario | Sync | Slice | `task`, heap | `task`, stack | `function`, heap | `function`, stack |
|---|---|---|---|---|---|---|
| `get_hit` | 225/4 (205/4) | 384/7 (384/9) | 857/10 (583/12) | 814/10 (505/13) | 1412/15 (1132/24) | 1188/14 (899/24) |
| `get_miss` | 352/6 (296/6) | 668/13 (694/16) | 1442/15 (1022/22) | 1378/15 (865/24) | 2491/25 (1972/41) | 2004/22 (1448/41) |
| `get_or_value` | 308/5 (295/7) | 635/11 (678/17) | 1401/17 (1040/22) | 1390/17 (924/25) | 2400/25 (1857/42) | 1903/22 (1375/42) |
| `get_or_error` | 234/3 (225/5) | 590/9 (639/16) | 16,960/340 (18,261/371) | 17,311/350 (18,543/384) | 2224/25 (1733/40) | 1711/21 (1234/39) |
| `tier_secondary` | 455/9 (438/10) | 834/18 (935/23) | 30,382/604 (20,945/427) | 30,800/618 (20,221/418) | 3021/40 (2559/56) | 2251/34 (1812/55) |
| `tier_get_secondary` | 456/9 (442/10) | 869/20 (963/25) | 2025/25 (1499/32) | 1913/25 (1263/35) | 3406/37 (2755/56) | 2657/32 (1974/56) |
| `pass1_value` | 265/5 (259/6) | 541/11 (605/15) | 1304/15 (1008/21) | 1259/15 (832/23) | 1852/23 (1521/32) | 1330/20 (1058/32) |
| `pass8_value` | 678/12 (686/20) | 1717/39 (2061/57) | 5407/50 (4326/91) | 4945/50 (3381/100) | 8432/142 (7414/186) | 5096/97 (4348/186) |
| `pass8_error` | 595/10 (608/18) | 1633/37 (1981/55) | 130,316/2648 (149,929/3048) | 132,478/2728 (150,819/3105) | 7341/140 (6568/164) | 4091/95 (3501/164) |

Per erased pass-through layer (`pass8` less `pass1`, over 7). `function`'s
"stack" column is the build that names the allocator (the last row of 28's
table):

| Per layer | Sync | Slice | `task`, heap | `task`, stack | `function`, heap | `function`, stack |
|---|---|---|---|---|---|---|
| a value | 59/1 (61/2) | 168/4 (208/6) | 586/5 (474/10) | 526/5 (364/11) | 940/17 (841/22) | 538/11 (470/22) |
| `not_found` | – | 168/4 (208/6) | 16,218/330 (18,692/380) | 16,489/340 (18,810/387) | 844/17 (765/20) | 452/11 (394/20) |

Nanoseconds per call (GCC / Clang), the best of seven runs of 200,000, on
the same shared VM, so read the ratios. The synchronous and the slice's
columns are the better of the two runs they were in:

| Scenario | Sync | Slice | `task`, heap | `task`, stack | `function`, heap | `function`, stack |
|---|---|---|---|---|---|---|
| `get_hit` | 13 / 13 | 28 / 25 | 59 / 41 | 58 / 40 | 94 / 86 | 96 / 72 |
| `get_miss` | 23 / 18 | 45 / 45 | 115 / 75 | 95 / 72 | 180 / 149 | 167 / 125 |
| `get_or_error` | 17 / 23 | 44 / 49 | 1,100 / 1,105 | 1,043 / 1,168 | 159 / 128 | 133 / 118 |
| `tier_secondary` | 31 / 49 | 63 / 80 | 1,968 / 1,333 | 1,980 / 1,311 | 238 / 225 | 180 / 158 |
| `pass1_value` | 15 / 20 | 42 / 39 | 96 / 67 | 86 / 61 | 120 / 132 | 105 / 81 |
| `pass8_value` | 38 / 45 | 125 / 132 | 428 / 324 | 379 / 257 | 649 / 525 | 429 / 389 |
| `pass8_error` | 37 / 47 | 131 / 158 | 7,636 / 10,296 | 7,958 / 9,799 | 522 / 461 | 365 / 329 |

27. **A layer of the slice costs a third to a sixth of a C++26 layer's
    instructions with GCC.** 168 against `task`'s 586 (526 from the
    async stack) and `function`'s 940 (538). With Clang it's 208 against 474
    (364) and 841 (470), so between a quarter and somewhat over a half.
    The synchronous layer costs 59 (61). In time, a layer of the slice
    takes 12 to 16 ns, of `task` 28 to 47, of `function` 44 to 76, and of
    the synchronous call 3 to 4.
28. **Of a `function` layer's 940 instructions, the heap is 195, the
    allocator's erasure 188 and readiness for an exception 19.** Four
    builds of the `function` baseline (`C26_ALLOC`) change one thing at a
    time:

    | `C26_ALLOC` | Frames from | The allocator reaches the callee | Allocation might throw | GCC | Clang |
    |---|---|---|---|---|---|
    | 0 | the heap | erased | yes | 940/17 | 841/22 |
    | 2 | the async stack | erased | yes | 745/17 | 652/22 |
    | 3 | the async stack | named in `queries<>` | yes | 557/11 | 469/22 |
    | 1 | the async stack | named in `queries<>` | no | 538/11 | 470/22 |

    In builds 0 and 2 the `function` types don't mention an allocator.
    Each takes what its caller's environment offers and hands it to its
    callee type-erased: stdexec presents it as a memory resource, whose
    `do_allocate` and `do_deallocate` cost 310 instructions a layer with
    GCC, where the named allocator's query and push cost 147. Erasure also
    adds 83 B to each layer's frame. In builds 1 and 3 the types name the
    allocator, so its concrete type crosses the erasure.

    Where allocation might throw, a `function` lists
    `set_error_t(std::exception_ptr)` among its completions (see 32), and
    in build 3 it can't be `noexcept`: P4223's argument that a `noexcept`
    outer `connect` makes the inner ones safe doesn't hold through an
    allocator the function names, which could be an adaptor that throws
    whatever it wraps. Nothing throws in any of these runs. The 19
    instructions with GCC are a type-erased box's constructor that it
    stops inlining; Clang's count doesn't change. An error path costs 19
    to 38 more per call, because `let_error` then visits a variant of two
    errors. The baseline's object code other than `task`'s is 21% to 24%
    larger in build 3 than in build 1 (GCC 72.4 KB to 89.6 KB, Clang
    44.3 KB to 53.6 KB).

    `task`'s two builds differ only in the allocator: 60 instructions a
    layer with GCC and 110 with Clang, which is `operator new` and
    `operator delete` against a push and a pop.
29. **A typed error costs a `task` layer about 16,000 instructions (19,000
    with Clang) and 330 to 390 indirect branches,** because it reaches the
    awaiting coroutine as an exception: each layer catches it and yields
    it again. `get_or_error`, one throw, takes about a microsecond, and
    `pass8_error` 8 to 10. `function` carries the error as a completion
    for less than a value costs it, and the slice for the same as a
    value.
30. **Results move twice per `task` or `function` layer, and never in the
    slice.** At depth 8 a value moves 17 times through `task`, 21 through
    `function` and 0 through the slice (a copy at the leaf in each). The
    key moves 17, 26 and 18 times. `get_or_value` moves the value and
    the fallback 16 times between them through `function`'s `let_error`,
    4 times through `task` and twice in the slice.
31. **A `task` layer's frame is 352 bytes, a `function` layer's 128, and
    the slice's 128, or 120 with its receiver inlined.** Frame storage on
    the async stack at depth 8: 3,024 B, 1,104 B and 1,024 B (960 B). A cache
    hit keeps 352 B and 240 B, where the slice pushes nothing.
32. **What the baselines needed, each of which the comparison includes:**
    - A typed error can't pass through `co_return co_await f()`. It
      arrives as an exception, which a `task` that declares no
      `exception_ptr` turns into `std::terminate`. A layer catches it and
      yields it again after the handler, since C++ allows no await inside
      one. `two_tier::fetch` awaits its second backend after its handler
      for the same reason.
    - `function` allocates in `connect`, and an allocation that fails
      throws from it. That reaches the caller as an exception only for a
      `function` connected before anything starts. The cache's body is
      `just(key) | let_value(...)`, and the `function` its second sender
      returns is connected inside `let_value`, while the outer operation
      runs. `let_value` catches what that `connect` throws and completes
      with `set_error(exception_ptr)`, so the outer `function` has to
      list that completion, and wouldn't compile until it did. Where the
      allocator's `allocate` is `noexcept` (build 1), the inner `connect`
      can't throw and the declarations are exactly the slice's.
    - `task` takes a coroutine's allocator only from `allocator_arg` as
      the coroutine's first parameter, as specified, and a member
      function's first parameter is its object. On the async stack each
      member function forwards to a static coroutine, for a call and one
      more move of the key per layer (26 key moves at depth 8, not 17).
    - GCC's counts for the baselines include about 75 instructions and 2
      indirect branches per string a scenario builds, which the slice's
      don't. With stdexec's algorithms in the translation unit, GCC stops
      inlining `std::string`'s constructor into the scenarios. It did the
      same to the slice's own scenarios when they shared the baselines'
      translation unit (every count rose by 76 and 2), which is why they
      don't. `ctl_sync_get_hit` is the synchronous cache hit compiled
      beside the baselines: 300/6 against 225/4, and with two strings
      436/9 against 308/5. Clang's counts don't change. The per-layer
      figures are differences, and don't include it.
33. **What a failed frame allocation does today depends on how the callee
    is written** (`checks_c26 fail`, which fails the n-th `operator new`
    of a call, for every n):

    | Call | Frame | What the caller sees |
    |---|---|---|
    | `function`, three pass-through layers | any of the 4 | `bad_alloc` thrown from `connect` |
    | `function`, cache miss (`let_value`) | 1st | `bad_alloc` thrown from `connect` |
    | | 2nd | `set_error(exception_ptr)` |
    | `function`, two tiers (`let_value`, `let_error`) | 1st | `bad_alloc` thrown from `connect` |
    | | 2nd, 3rd | `set_error(exception_ptr)` |
    | `function`, `get_or` (`let_error` over its callee) | 1st, 2nd | `bad_alloc` thrown from `connect` |
    | `task`, three pass-through layers; cache miss | 1st | `bad_alloc` thrown from the call that returns the task |
    | | later | `std::terminate` (no `exception_ptr` declared) |

    A pass-through `function` connects its callee inside its own
    `connect`, so a whole chain allocates before anything starts. A body
    that calls from `let_value` connects at run time, and the failure is
    then a completion. A coroutine allocates when it's called, which for
    every frame but the first is while its caller runs. What the slice
    does is 41 and 42.

### Where a layer's instructions go

![Where one layer's instructions go](figures/layer-breakdown.svg)

One erased pass-through layer, GCC, VARIANT, `CHAIN`, receivers stored:
each instruction a layer executes (`pass8_value` less `pass1_value`, by
address, under Callgrind with `--dump-instr=yes`), classified by the
function it's in and the source line it was inlined from. The synchronous
layer is one function, `yard::pass_store::fetch`. An instruction that
serves two purposes is counted where its source line puts it.

| What | Slice | Sync | Extra |
|---|---|---|---|
| The argument: moving the key into the `function` (27), and again into the inner call's parameter (29); destroying both (7) | 63 | 32 | 31 |
| Entries and exits of the layer's functions: saved registers, stack adjustment, returns | 22 | 12 | 10 |
| Hardening, the toolchain's default: the stack protector, `endbr64` | 10 | 7 | 3 |
| The async stack: pushing the frame (11), popping to the mark at completion (12) | 23 | 0 | 23 |
| Liveness flags of the awaited call's two slots: set, tested, cleared | 10 | 0 | 10 |
| Constructing the `function` (3) and the body in its frame (4) | 7 | 0 | 7 |
| The virtual call | 8 | 7 | 1 |
| The erased call: build the record, note the async stack's top, call `submit` | 12 | 0 | 12 |
| The destination lookup (`CHAIN`) | 4 | 0 | 4 |
| Completing: load the caller's record, return its resume function | 4 | 0 | 4 |
| The root's loop running the handle that came back | 4 | 0 | 4 |
| The body's own work (`++calls`) | 1 | 1 | 0 |
| | 168 | 59 | 109 |

34. **The protocol's own steps are 24 of a layer's 109 extra
    instructions.** The erased call, the destination lookup, the
    completion and the root's loop. The argument is 31, the async stack 23,
    the entries of three more out-of-line functions and their hardening
    13, the liveness flags 10, and construction 8 with the virtual call's
    one.
35. **The three extra indirect branches are `submit`, the destination
    lookup and the resume.** The virtual call is the fourth, which the
    synchronous layer makes too. A layer runs in four functions: the
    virtual function, which only constructs the `function` (33
    instructions), the generated `submit` (92), the caller's destination
    function (5), and the caller's resume function (34). The root's loop
    calls each layer's resume function in turn (4 a layer), because a
    completion returns its caller's handle and doesn't call it.
36. **The classification predicts what removing the hardening does.**
    Built with `-fno-stack-protector -fcf-protection=none`, a layer costs
    158 instructions and the synchronous one 52, as the table's 10 and 7
    say. The other rows aren't checked this way.
37. **Clang's layer differs in shape, and wasn't classified by
    instruction.** Its 208 are the generated `submit` (52), the awaited
    call's slot constructor, which it leaves out of line and which saves
    six registers (49), two calls to `memmove` for the key's moves (36,
    and the 2 extra indirect branches of finding 17), the resume function
    (32), the virtual function (31), the destination function (4) and the
    root's loop (4). It has no stack protector by default.

### Reducing a layer

Three build switches, each removing one of the costs in 34's table, counted
alone and together. VARIANT, `CHAIN`, receivers stored unless it says
otherwise:

- `SLICE_NO_LIVE_FLAGS`: an awaited call's two slots don't record whether
  they're occupied. A lowered body knows, as it knows its suspension point.
- `SLICE_ARGS_BY_REF`: the interfaces take their parameters by rvalue
  reference, so the key is moved once, into the `function`. It stands in for
  arguments in place (W-145), a `function` whose curried arguments the
  call's own argument expressions initialize. The synchronous yardstick
  keeps its by-value parameters, and its one move.
- `SLICE_DIRECT_ENTRY`: an interface's virtual function is the entry point,
  `name_submit(args, k, sp)`, and `name(args...)` is an inline function
  that only gathers the arguments (W-150). The caller holds a
  `direct_function`, which names the entry statically.

Per erased pass-through layer (`pass8_value` less `pass1_value`, over 7),
instructions/indirect branches:

| Build | GCC | Clang |
|---|---|---|
| The slice as it was | 168/4 | 208/6 |
| No liveness flags | 158/4 | 177/6 |
| Arguments by reference | 134/4 | 144/5 |
| Direct entry | 143/3 | 156/5 |
| No flags, by reference | 124/4 | 134/5 |
| Direct entry, by reference | 117/3 | 127/4 |
| Direct entry, no flags | 133/3 | 147/5 |
| All three | 111/3 | 117/4 |
| All three, receivers inlined | 103/3 | 114/4 |
| … without the stack protector and CET | 100/3 | 114/4 |
| All three, `RECORD` in place of `CHAIN` | 107/2 | 119/3 |
| The synchronous layer | 59/1 | 61/2 |

46. **The three reductions bring a layer from 168 instructions and 4
    indirect branches to 111 and 3 with GCC, and from 208 and 6 to 117 and
    4 with Clang.** With receivers inlined it's 103 (114). R8 estimated 110
    to 120 and 3. The extra over a synchronous layer falls from 109 to 52
    with GCC (44 inlined), and from 147 to 56 with Clang.
47. **Each alone: the flags are 10 (31 with Clang), the argument's second
    move 34 (64), the direct entry 25 (52).** GCC's 10 and 34 are what 34's
    table gave the flags and the argument (10 and 31). The direct entry
    saves more than R8's 10 to 14, because the function that only built
    the `function` is now inline in its caller. The three overlap: together
    they save 57 with GCC, not 69. Clang gains more from each because each
    also lets it inline something it had left out of line (37): with the
    flags gone, the awaited call's slot constructor.
48. **One of the layer's four indirect branches goes, the descriptor's
    `submit`.** The three left with `CHAIN` are the virtual call, the
    destination lookup and the resume. With `RECORD` it's two: the virtual
    call and the resume. Clang's others are `memcpy` for the key (17), one
    fewer with the argument moved once.
49. **4A's place among the destination designs doesn't change.** In the
    reduced build `CHAIN` costs 111 instructions a layer against `RECORD`'s
    107 with GCC, and 117 against 119 with Clang, still for one more
    indirect branch.
50. **With receivers inlined, a reduced layer's frame is 96 bytes, from
    120,** or 112 with the direct entry alone: the `function` in the frame
    no longer holds a descriptor pointer, and the slots no flags. At depth 8 the key moves 10 times, the
    synchronous call's 8 and the root's two, where it moved 18 times.

    Per call, all three, receivers stored, GCC (Clang):

    | Scenario | Sync | As it was | Reduced, `CHAIN` | Reduced, `RECORD` |
    |---|---|---|---|---|
    | `get_hit` | 225/4 (205/4) | 384/7 (384/9) | 356/7 (339/8) | 349/6 (332/7) |
    | `get_miss` | 352/6 (296/6) | 668/13 (694/16) | 564/12 (595/14) | 542/9 (562/11) |
    | `get_or_value` | 308/5 (295/7) | 635/11 (678/17) | 519/10 (522/13) | 501/8 (519/11) |
    | `get_or_error` | 234/3 (225/5) | 590/9 (639/16) | 473/8 (483/12) | 454/6 (479/10) |
    | `tier_secondary` | 455/9 (438/10) | 834/18 (935/23) | 709/16 (751/19) | 703/13 (749/16) |
    | `pass1_value` | 265/5 (259/6) | 541/11 (605/15) | 452/10 (470/12) | 445/8 (468/10) |
    | `pass8_value` | 678/12 (686/20) | 1717/39 (2061/57) | 1229/31 (1289/40) | 1194/22 (1301/31) |
    | `pass8_error` | 595/10 (608/18) | 1633/37 (1981/55) | 1145/29 (1209/38) | 1110/20 (1221/29) |
    | `five_value` | – | 713/15 (791/21) | 568/13 (565/16) | 561/10 (575/13) |

    The checks pass with each switch alone and with all three, in all four
    destination designs with receivers stored and inlined, and `checks_fail`
    with all three where a push reports failure.

### Where indirect calls are dear

Retpolines replace every indirect branch in the slice's own code with a
thunk the processor can't predict (GCC `-mindirect-branch=thunk`, Clang
`-mretpoline`, both with `-fcf-protection=none`, which GCC requires; the
standard library is as distributed). kCFI checks a hash before each
indirect call (Clang `-fsanitize=kcfi`). Nanoseconds per call, the best of
five runs of 3,000,000, GCC / Clang:

| Scenario | Sync | `CHAIN` | `RECORD` | Sync, retpolines | `CHAIN`, retpolines | `RECORD`, retpolines |
|---|---|---|---|---|---|---|
| `pass8_value` | 51 / 52 | 172 / 171 | 160 / 161 | 176 / 183 | 616 / 676 | 480 / 530 |
| `five_value` | – | 65 / 60 | 64 / 61 | – | 217 / 230 | 173 / 184 |
| `get_miss` | – | 54 / 58 | 56 / 56 | – | 178 / 182 | 133 / 136 |
| `pass8_value`, reduced (46), GCC | | 131 | 109 | | 505 | 366 |

59. **With retpolines, time follows the count of indirect branches, and
    4A is no longer within noise of the pointer tables.** Each indirect
    branch costs about 10 to 11 ns here, in every column: 444 ns more for
    `CHAIN`'s 39 at depth 8, 320 for `RECORD`'s 30, 125 for the
    synchronous call's 12. So `CHAIN` takes 28% longer than `RECORD` at
    depth 8 with either compiler, 25% with five completions and 34% on a
    cache miss, where without retpolines no timing separated them (9). In
    the reduced build it's 38%.
60. **The asynchronous call's ratio to the synchronous one is about the
    same with retpolines as without,** 3.5 against 3.4 at depth 8 with
    GCC, because its indirect branches outnumber the synchronous call's
    about as its instructions do. The direct entry is worth more there: it
    removes one of a layer's four.
61. **kCFI costs 2 to 3 instructions per indirect call and no measurable
    time.** A Clang layer goes from 208 to 218 instructions with `CHAIN`
    and from 210 to 216 with `RECORD`. Clang's CFI proper (`cfi-icall`)
    needs LTO, which would remove the separate compilation the bench
    depends on, so it isn't measured.

### Smaller gaps

62. **The machine stack doesn't deepen on the way out of a call, and on
    the way in it deepens less than a synchronous call's, or not at all**
    (`stack_depth.cpp`, bytes of machine stack per pass-through layer,
    between depths 1, 8 and 40):

    | | GCC | Clang |
    |---|---|---|
    | The slice, on the way in | 112 | 0 |
    | … reduced (46) | 48 | 0 |
    | The synchronous call | 80 | 96 |
    | The slice, on the way out | 0 | 0 |

    A completion returns a handle to the root's loop, so nothing nests on
    the way out, whether the leaf completed inline or from the event loop,
    and in EAGER too, since a `function`'s completion is an erased handle.
    On the way in each layer's entry point calls the next. Clang makes
    that a tail call, so 40 layers use the machine stack of one. GCC
    doesn't, with or without the stack protector. The root's 4 KiB of
    async stack is on the machine stack besides.
63. **VARIANT's object code is smaller than TYPED's in statically composed
    chains, and the same behind `function`s.** `build_time.cpp`'s chain
    compiled alone, text and data: 2.4 KB against 3.4 KB at depth 8 and
    11.6 KB against 15.7 KB at depth 32 with GCC, 2.5 KB against 2.8 KB
    and 13.2 KB against 13.7 KB with Clang. The stores are byte for byte
    the same size in both modes.
64. **In a long statically composed chain, inlined receivers save a
    fifth to a quarter of the instructions with GCC and an eighth to a
    fifth with Clang, and cost GCC build time.** `build_time.cpp`'s chain
    of `then`s, VARIANT, no firewall, instructions per run stored →
    inlined: 103 → 85, 176 → 136, 329 → 243 and 672 → 528 at depths 8,
    16, 32 and 64 with GCC, and 151 → 120, 303 → 256, 607 → 528 and
    1,215 → 1,072 with Clang. That's the folding 25 expected and couldn't
    show. Build time, one run each: GCC 7.3 → 8.3 s at depth 32 and 87 →
    95 s at 64, and TYPED 6.8 → 12.7 s at 64; Clang unchanged (6.4 → 6.5
    s, 48.7 → 48.2 s).
65. **A firewall crossing still costs GCC more with receivers inlined, and
    Clang less than nothing.** At depth 32 with a firewall every 8 levels
    GCC runs 456 → 415 instructions (so a crossing is 32 stored and 43
    inlined, over 329 and 243 without firewalls), and Clang 633 → 416,
    which is fewer than its 528 without firewalls. One thing GCC does at
    each crossing is visible in the disassembly: with receivers stored, a
    segment's function begins by loading one pointer per level of the
    segment, receiver to parent, to reach where its completion goes.
    That isn't the whole of the 32, and inlining removes those loads
    without making the crossing cheaper, so the question stays open.
66. **Clang's layer by source file.** An erased layer's instructions
    attributed to the file of the line each was compiled from (Callgrind
    with debug information, `pass8_value` less `pass1_value`, over 7),
    which is approximate under inlining:

    | File | GCC | Clang |
    |---|---|---|
    | `function.hpp`: the entry point, the record, the resume and destination functions | 55 | 41 |
    | `std::string` (`basic_string.h`, `char_traits.h`) and, for Clang, `memmove` in the C library | 63 | 75 |
    | `handle.hpp`: the awaited call's slots and the handles | 15 | 38 |
    | `stack.hpp`: push and pop | 19 | 21 |
    | `kv.hpp`: the body | 11 | 15 |
    | `stores.cpp`: the virtual function and the factory | 5 | 18 |
    | | 168 | 208 |

    GCC's column agrees with 34's table where they overlap (the argument
    63, the async stack 23 there and 19 here). Clang's extra 40 are in the
    slots (23, the constructor it leaves out of line, 37), the key's moves
    (12, through `memmove`) and the virtual function (13), less 14 in
    `function.hpp`. The first two are what 47's reductions remove.

### A defaulted completion function

`TH_SET_VALUE_CPO` makes `complete_with`, which `just` and every algorithm
complete through, a defaulted completion function: a receiver that would
rather be handed the values takes them, and for any other the payload is
constructed at the receiver's destination and the completion delivered,
as before. `then`'s receiver takes them: it applies its function to the
arguments where they are, and nothing is constructed in its operation.

Instructions per run of `build_time.cpp`'s chain of `then`s over `just`,
VARIANT, no firewall, default → customized:

| Chain | Receivers | GCC, depth 8 | GCC, depth 32 | Clang, depth 8 | Clang, depth 32 |
|---|---|---|---|---|---|
| Functions that may throw | stored | 103 → 66 | 329 → 280 | 151 → 262 | 607 → 1,085 |
| | inlined | 85 → 35 | 243 → 89 | 120 → 43 | 528 → 47 |
| `noexcept` functions | stored | 9 → 9 | 29 → 29 | 7 → 7 | 112 → 81 |
| | inlined | 9 → 9 | 29 → 29 | 7 → 7 | 7 → 7 |

67. **The defaulted completion function helps where outcomes meet, and
    only once receivers are inlined.** In a chain whose functions may
    throw, every level joins a value with an error. With receivers inlined
    the customized `then` takes GCC from 85 to 35 instructions at depth 8
    and from 243 to 89 at depth 32, and Clang from 528 to 47 at depth 32.
    With receivers stored it saves GCC 15% to 36% and costs Clang 73% to
    79%. It also takes about a third off that chain's build time at depth
    32 (GCC 7.4 s to 4.4 s, Clang 6.5 s to 4.3 s, one run each).
68. **Where there's one outcome, and behind a `function`, it changes
    nothing.** A chain of `noexcept` functions is already folded: 9
    instructions at depth 8 with GCC and 7 with Clang, either way. The
    slice's scenarios that compose algorithms count within 6 instructions
    of the default (`generic_then` 281 → 287 with GCC and 264 → 266 with
    Clang, `or_else_error` and `pass8_value` unchanged), and a string moves
    as often (6 times through `then(just(s), id)`). At the erasure the
    callee's receiver is the record, which takes no arguments, so the
    payload is constructed at its destination as before. The checks pass
    with the switch, receivers stored and inlined.

### A C++26 sender, adapted

`adapt(s)` (`adapt.hpp`) makes a C++26 sender a sender of this protocol.
Its operation holds `s`'s operation state, connected to a C++26 receiver
that constructs each completion's payload at the adaptor's receiver's
destination and then delivers the completion. A C++26 completion is a
call, with no handle to return, so if `s` completes inside its `start` the
adaptor's `start` returns the handle, and a later completion is run where
it arrives. `adapt_bench.cpp` does the same work twice, composed from this
protocol's algorithms and from stdexec's through `adapt`, in one
translation unit. Instructions/indirect branches per call (`adapt.sh`):

| Scenario | GCC, native | GCC, adapted | Clang, native | Clang, adapted |
|---|---|---|---|---|
| `then(just(str), id)` behind a `function` | 270/3 | 297/4 | 244/6 | 265/7 |
| `then(just(6), +1)` behind a `function` | 140/3 | 149/3 | 74/0 | 118/2 |
| `then(just(6), +1)` at the root | 42/0 | 77/0 | 30/0 | 50/0 |

69. **Adapting a C++26 sender costs 9 to 35 instructions with GCC and 20
    to 44 with Clang, and no allocation.** Behind a `function` the string
    case also costs one more indirect branch, one more move of the value
    (7 against 6) and 8 bytes of frame (96 against 88); the integer case
    costs 40 bytes of frame (72 against 32, receivers inlined), which is the adaptor's handle
    and flag and stdexec's operation state. Clang's native integer case
    behind a `function` has no indirect branches because the factory is in
    the caller's translation unit here and Clang inlines through the
    `function`; its adapted case isn't, so that row overstates the
    adaptor. Not forwarded: the environment. The adapted sender sees no
    stop token, scheduler or frame allocator.

### Three of P4014R2's examples

`extra.hpp` has three of the paper's examples as hand-lowered bodies,
chosen because each needs something the spine doesn't exercise:
`checks_extra.cpp` runs them. The rest of the paper's examples are
deferred (question 12).

70. **The retry loop (14.2) runs in the storage of one attempt.** A body
    that catches every error of the call it awaits and makes the call
    again, with a value or stopped passing through to its caller. Each
    attempt's frames are released before the next is started, so after
    500 failures the frame storage's high-water mark is what one attempt
    needs (272 B), with no slab. Stopped isn't caught.
71. **The backtracker (14.1) is a `function` that awaits itself.** The
    paper's sender version needs a type-erased sender per level, which
    C++26 doesn't have and which allocates. Here a search of a 1,023-node
    tree makes 2,047 calls with no heap allocation, in 1,840 B of frames
    at its deepest (184 B a level). A null node and a match answer without
    pushing a frame. A 300-level search needs 55 KB and takes 13 slabs
    from `operator new`, since a slab isn't kept once it's empty.
72. **A compound result (12.10) is a completion with two values,** which
    crosses the erasure as one payload and is constructed in the awaiting
    body's frame, where the body reads both.

### More than one thread, and more than one strand

`fork.hpp` has `own_strand<Bytes>(child)`: `child` gets a strand of its
own, whose first slab is inside the adaptor's operation, as its frame
allocator. Frames on one strand are released in the order opposite to
that in which they were pushed, which holds along one sequential path and
not between a `when_all`'s children once their calls overlap. The rest of
the environment passes through.

73. **A call completes on another thread with nothing added.** Two layers
    over a leaf that answers from a pool's thread: the root is started on
    one thread and completed on the pool's, with the value or the typed
    error. The completion is an erased handle in the pool's queue, and
    the layers above are resumed by that thread's loop.
74. **Three calls on three contexts, each on a strand of its own
    (P4014R2 13.1's sensors),** join in a `when_all`, 2,000 times, with
    the right answer every time, and with one sensor's typed error.
    Nothing is allocated from `operator new`: each fork's 512-byte first
    slab is in the `when_all`'s operation. ThreadSanitizer reports
    nothing, receivers stored and inlined (GCC; Clang's runtime isn't in
    the sandbox).
75. **A stop request crosses two `function`s.** A `when_all` of a call
    that fails at once and one whose leaf is still queued, two layers
    down: the leaf asks its receiver's stop token when it runs, sees the
    request and completes stopped, and the `when_all` completes with the
    first call's error. The token reaches the leaf through each record's
    stop-token query (12.8's example is the same query).
76. **What this doesn't settle about forks.** `own_strand` is written at
    each fork by hand, with a slab size chosen by hand. Whether `when_all`
    should do it for every child, where a detached child's strand lives
    (an async scope's `spawn`), and what a strand's first slab should be
    are W-141's questions, and they're open. Without `own_strand`, two
    children that both wait on one strand break it: the first to complete
    pops the other's frames. The checks don't show that failing, because
    it's undefined behaviour.

### What the later builds left alone

77. **The default build counts as it did before the switches existed.**
    Every scenario of 1c45079's bench has the same instructions and
    indirect branches now, with both compilers, except `task`'s error
    paths, which moved by up to 3%: an exception's cost depends on where
    the unwinder finds things in the binary, which adding code changes.
    Two things were needed to keep it so. The `eager_pass` stores are
    outside `world`: inside it they changed its size, which moved the
    scenarios' keys on the machine stack and with them the C library's
    string functions' counts (the synchronous `pass8_value` with Clang
    went from 686 to 704, and `function`'s baselines by up to 18). And the
    code that pushes a frame is written through a macro, so that only the
    build where `push` returns null gets the lambda that build needs:
    with the lambda everywhere, GCC's `get_miss` came out 44 instructions
    cheaper, which isn't explained.

### A frame allocation that fails

The slice allocates a callee's frame when the callee starts, so a failure
can't be thrown from `connect`. Two builds look at reporting it to the
caller as a completion.

`SLICE_OVERFLOW_SLOT` adds `set_error_t(overflow)` to the completions of
the spine's functions (`get`, `fetch`, `get_or`), and nothing sends it: the
cost of the slot alone.

`SLICE_PUSH_THROWS` is the whole path. The async stack's `push` isn't
`noexcept`, and throws `std::bad_alloc` when it's told to fail or, if the
stack is capped, when the first slab is full. Every `function` asks whether
its frame allocator's push can throw and, since it can, completes with
`set_error_t(std::exception_ptr)` besides what it declares. The callee's
entry point catches what a push throws and completes the caller's record
with it. Only a push throws, and it throws before the frame it was for
exists, so there is nothing of the failed call's to destroy. By default
push is `noexcept`, grows the stack from `operator new`, and a failure
ends the program.

![Object code added by being ready for a failure that never happens](figures/readiness-code-size.svg)

38. **An unused completion costs a call no instructions, and 8% of the
    stores' object code.** All eleven scenarios counted have the same
    instructions and indirect branches with it, with both compilers. The
    slice's stores grow from 29.0 KB to 31.3 KB with GCC and from 24.3 KB
    to 26.2 KB with Clang (code, unwind tables and the records' tables),
    for the resume function every awaiting body gets for it.
39. **Code that handles its callee's completions has to pass the new one
    on.** `or_else`'s `upon_error` function took `not_found` alone, and is
    offered every error its callee declares. Four bodies in `kv.hpp`
    treated anything that wasn't `not_found` as the value (the cache,
    `two_tier::get`, and both `get_or`s) and now pass on what they don't
    handle. They had compiled with the unused completion, and would have
    written a failure where the value goes.
40. **Being ready for a frame allocation to throw costs today's `function`
    almost no instructions and a fifth to a quarter more code.** That is
    build 3 against build 1 in 28.
41. **With `SLICE_PUSH_THROWS` a failed push reaches the root as
    `set_error(exception_ptr)` from any depth, before or after a
    suspension, and leaves the async stack empty.** `checks_fail` fails
    each of a call's pushes in turn, under ASan and UBSan, in all four
    destination designs with receivers stored and inlined:

    | Call | Pushes | Each failing push | Layers that had run |
    |---|---|---|---|
    | three pass-through layers | 3 | `error:bad_alloc` | 1, 2, 3 |
    | the same over a deferred leaf | 4 | `error:bad_alloc` | 1, 2, 3, 3 |
    | cache miss | 1 | `error:bad_alloc` | |
    | cache miss, deferred leaf | 2 | `error:bad_alloc` | |
    | two tiers, second backend | 1 | `error:bad_alloc` | |
    | two tiers, deferred first backend | 2 | `error:bad_alloc` | |
    | `get_or`, error path | 1 | `error:bad_alloc` | |
    | `when_all` of a one-layer and a two-layer chain | 3 | `error:bad_alloc` | 3, 2, 3 |

    The second push of the deferred two-tier call happens from the event
    loop, after the body has suspended.
42. **What had already run is the difference from allocating in
    `connect`.** A layer's own work (here, counting the call) is done
    before its callee's frame is pushed, so when the third layer's push
    fails, three layers have run. Today's `function` allocates all of a
    pass-through chain's frames in the root's `connect`, before any of
    them runs (33). In the `when_all`, the other child ran whichever push
    failed.
43. **Reporting the failure costs a call that doesn't fail 4 instructions
    a layer with GCC and none with Clang.** A layer is 172/4 (208/6)
    against 168/4 (208/6). GCC's four are one more register saved and
    restored in the callee's entry point, to keep the record and the stack
    for the handler. Per call it's 3 to 18 more with GCC and between one
    fewer and 9 more with Clang, with the same indirect branches.
44. **It costs 14% to 17% of the stores' object code, about what
    exceptions cost the synchronous code.** The slice's stores grow from
    29.0 KB to 34.0 KB with GCC and from 24.3 KB to 27.6 KB with Clang.
    About half of that is the completion's slot (38), and the rest the
    handlers and their tables. For comparison, the synchronous yardstick's
    stores (`sync_size.sh`), in bytes of code, exception tables and unwind
    tables:

    | Build | GCC | Clang |
    |---|---|---|
    | Calls may throw (the default) | 8864 + 235 + 1608 | 5603 + 336 + 1744 |
    | Every virtual function `noexcept` | 8369 + 80 + 1296 | 5414 + 308 + 1720 |
    | `-fno-exceptions` | 8044 + 0 + 1208 | 5101 + 0 + 1504 |

    Exceptions cost that code 16% (GCC 15.7%, Clang 16.3%), of which a
    callee that might throw accounts for 9.9% with GCC and 3.2% with
    Clang; the rest comes from what its own code can throw. Today's `function` pays 21%
    to 24% (40). The three are different code, so the percentages compare
    only roughly.
45. **Counts that changed for reasons other than the design, each
    explained:**
    - `pass40_value` costs 2 instructions more than before in every
      build, with both compilers: the test of the cap when the stack
      grows a slab. The other 74 counts are unchanged.
    - GCC's `get_miss` was 10 instructions cheaper with the unused
      completion when the cache's body treated it as the value. It isn't
      now that the body passes it on.
    - The baselines' erased allocator (28): a memory resource's
      `do_allocate` and `do_deallocate`.
    - Build 3's 19 instructions a layer with GCC, and its error paths
      (28).
    - Not explained: Clang's layer, which is broken down by function
      only (37).

### Other ways to report it, where it's allocated, and who chooses

Builds that each change one thing about `SLICE_PUSH_THROWS`:

| Build | What changes |
|---|---|
| `SLICE_PUSH_FAILURE_TYPED` (with `SLICE_PUSH_THROWS`) | `push` throws, and the failure is reported as `set_error(stack_exhaustion)`, a type derived from `bad_alloc` |
| `SLICE_PUSH_RETURNS` | `push` is `noexcept` and returns null; the code that asked for the frame completes with `set_error(stack_exhaustion)`. No exception anywhere |
| `SLICE_PUSH_ABANDON` | `push` throws, and the failure is no completion. Every record's table has one more entry, `abandon`, which releases what that caller holds for the call and returns its own caller's `abandon`, up to the root. No signature declares it, and no algorithm sees it |
| `SLICE_PUSH_POLICY` (with `SLICE_PUSH_THROWS`) | The caller chooses. A strand ends the program on a failed push unless its owner told it to report, and an environment says which it offers by its frame allocator's type |
| `SLICE_ALLOC_CONNECT=1` (with `SLICE_PUSH_THROWS`) | Frames are allocated in `connect`, and a failure is thrown from it, as with P4223R2's `function` |
| `SLICE_ALLOC_CONNECT=2` (with `SLICE_PUSH_THROWS`) | Frames are allocated in a `noexcept` `connect`, which keeps a failure for `start` to report as a completion |

What being ready costs when nothing fails. Instructions/indirect branches
per erased layer, and the stores' object code (`size`'s text and data,
with the yardstick left out) over the default build's 32.7 KB with GCC
and 27.1 KB with Clang. The stores include a layer added with these
builds (`eager_pass`), so the base isn't 38's and 44's:

| Build | Layer, GCC | Layer, Clang | Code, GCC | Code, Clang |
|---|---|---|---|---|
| Default: a failed push ends the program | 168/4 | 208/6 | | |
| An unused completion slot (38) | 168/4 | 208/6 | +8.4% | +8.4% |
| `SLICE_PUSH_THROWS` | 172/4 | 208/6 | +18.0% | +14.3% |
| … reported as `stack_exhaustion` | 172/4 | 208/6 | +18.5% | +15.0% |
| … with the caller choosing | 172/4 | 208/6 | +18.4% | +14.3% |
| `SLICE_PUSH_RETURNS` | 174/4 | 210/6 | +13.0% | +13.6% |
| `SLICE_PUSH_ABANDON` | 172/4 | 210/6 | +18.8% | +17.4% |
| Allocated in `connect`, thrown | 202/5 | 236/7 | +27.6% | +28.9% |
| Allocated in `connect`, kept for `start` | 206/5 | 228/7 | +35.6% | +35.0% |

51. **Every way of reporting passes `checks_fail`:** each failing push
    reaches the root as the build's kind of failure, and the async stack
    is left empty, with receivers stored and inlined. With `abandon` the
    `when_all` call isn't probed: `when_all` has no `abandon`, because its
    other children would have to finish first, and that isn't designed.
52. **A typed error saves nothing.** `set_error(stack_exhaustion)` costs
    the same instructions as `set_error(exception_ptr)` and half a percent
    more code. The entry point still catches.
53. **A `push` that returns null is the cheapest in code and the dearest in
    instructions:** 13% more code against 14% to 18%, and 6 instructions a
    layer with GCC against 4 (2 against none with Clang), for the test
    after each push. Every site that pushes needs a completion to give the
    failure to, which here is five sites, written once (`SLICE_WITH_FRAME`).
54. **`abandon` doesn't save code as built.** It costs 17% to 19%, more
    than the completion it replaces. Each awaiting body still gets a
    function for it, as it got a resume function for the failure's
    completion, and the entry point's handler is the same. The saving
    this was meant for needs one `abandon` function shared by every frame
    whose clean-up is trivial, which isn't built: such a function has to
    find its caller's record without knowing the frame's type, and a
    frame here holds its awaited call's arguments, which aren't trivial
    to destroy. What `abandon` does give is the semantics of a completion
    that algorithms don't see: no signature changes, and `upon_error`'s
    function is offered only what the call declares.
55. **With frames allocated in `connect`, a direct-style body's callees
    still fail while it runs.** `checks_fail`, three pass-through bodies,
    by which push fails:

    | Cell | 1st | 2nd | 3rd | 4th |
    |---|---|---|---|---|
    | `start`, completion | completion; 1 started | completion; 2 | completion; 3 | no 4th push |
    | `connect`, thrown | thrown from the root's `connect`; 0 | completion; 1 | completion; 2 | completion; 3 |
    | `connect`, kept for `start` | completion; 1 | completion; 2 | completion; 3 | completion; 4 |

    A body connects the call it awaits when it reaches the await, so only
    the root's own frame is allocated before anything runs. In the cell
    that throws, the body is where `let_value` is in 33: it catches what
    its callee's `connect` throws and completes with it, so its `function`
    carries the failure's completion all the same. The fourth push is the
    leaf's frame, which a callee that pushes only what it keeps never
    needs.
56. **Only a chain of functions that return their callee's `function`
    allocates everything up front.** `eager_pass` is that layer, written
    as P4223's examples are. Three of them, by which push fails:

    | Cell | Any push |
    |---|---|
    | `start`, completion | completion; as many started as layers above the failure |
    | `connect`, thrown | thrown from the root's `connect`; nothing started |
    | `connect`, kept for `start` | completion, from `start`, before the leaf is reached |

    In both `connect` cells each layer's own code (its factory) has run by
    then, because `connect` is what runs it.
57. **Allocating in `connect` costs 30 to 34 instructions and one indirect
    branch more a layer with GCC (20 to 28 with Clang), and 28% to 36% more
    code where `start` costs 14% to 18%.** The entry is in two parts, and
    the callee's whole operation is pushed whether or not it waits: a
    cache hit costs 414 to 437 instructions against 387. This is 10 and
    12's finding again, in the present code. A `when_all` over one async
    stack doesn't work in these cells at all: its children's frames are
    all pushed before any starts, and the first child to complete pops
    the rest.
58. **A `function`'s completions follow the environment it's connected
    in.** With `SLICE_PUSH_POLICY`, `fetch_fn` completes with its two
    declared signatures in an environment whose frame allocator doesn't
    report, and with `set_error(exception_ptr)` as well in one whose
    allocator does (`static_assert`s in `checks_policy.cpp`), and so does
    statically composed code above it. Behind the erasure the callee can't
    see which it was given, so the wire always has the failure's slot and
    the callee is always compiled to report; a caller whose allocator
    doesn't report fills that slot with a function that's never reached.
    `checks_policy` makes the same 40-layer call from three roots: it
    completes with the value where the stack grows, with `bad_alloc` where
    the stack is capped and reports (35 layers had started), and the
    program ends where the stack is capped and doesn't report. Choosing
    costs nothing over `SLICE_PUSH_THROWS`: the same instructions and
    0.1% of code. Not built: a `function` that names the allocator in its
    queries, and a caller changing the allocator for part of a call
    (`write_env`).

### Tail returns (TAIL mode, 2026-12-02)

Robert Leahy's proposal for guaranteed tail calls (`tail_return`, with
`tail_callable` functions), prototyped in GCC as `[[gnu::tail_return]]` and
`[[gnu::tail_callable]]`
([gcc-mirror/gcc@799f83b](https://github.com/gcc-mirror/gcc/commit/799f83bb9d3d03fb834accb279b446443bc50816),
x86-64 only), could do what the returned handle does: keep a delivery made
from inside another from nesting. `typed-handle/`'s TAIL mode (branch
`tail-returns`, findings 35 to 40 of its README) tested that in statically
composed code. Here it is carried across `function`: every delivery from
inside another, every erased entry point and every resume function is a
guaranteed tail call, and nothing comes back but `no_operation`. The
headers take `typed-handle/`'s TAIL changes; the destinations, the async
stack, release at completion and the bodies' logic are unchanged.

Built with that commit on GCC trunk (`17.0.0 20261128`), without
sanitizer runtimes. Every number in this section is from that compiler,
for both modes, so they differ from the rest of this README (GCC 13.3).
VARIANT's counts were measured from `slice` (ab2682b) and from this
change, and are identical. TAIL is built for the default configuration
only: no failed-push reporting, no allocation in `connect`, no defaulted
completion function, and no `erase_handles`, which would have no handle to
erase (each `#error`s or fails a `static_assert`).

78. **What it took, beyond `typed-handle/`'s list.** About 60 functions
    marked `tail_callable` and 90 returns marked as tail returns in
    `function.hpp`, `kv.hpp`, `extra.hpp`, `fork.hpp`, `adapt.hpp` and
    `stack.hpp`, and 21 places written differently for TAIL mode. Every
    new kind is something local that would have crossed the tail call:
    - *The factory's sender.* It's a local of the entry point. Passed by
      value it would have to be trivially copyable, because the x86-64
      ABI passes any other class by the address of a copy in the
      caller's frame; GCC reported that as "inlining failed ... function
      body can be overwritten at link time", not as a tail-return error.
      `std::tuple` isn't trivially copyable, so a body's sender hands
      over its parts (`parts_t`, `submit_parts(rcvr, parts...)`), and any
      other sender is connected on the strand before the tail call
      (`connect_pushed`), which then starts it.
    - *A body on the machine stack.* A leaf that answers inline, a cache
      hit and a `completes_inline` body are locals of the entry point,
      gone before their completion's tail call. Each is written as a
      static function of its parts with the receiver by value
      (`now_parts`, `start_parts`), and completes through `later_from`,
      which passes the handle rather than the receiver.
    - *A closure over a local.* `flaky5`'s call captured its frame
      pointer by reference; GCC rejected it, and it captures by value.
    - *Branches*, as in `typed-handle/`: where a branch's work isn't a
      handle, it's written out as `if`s (seven places).

    The C++26 adaptor needed nothing new: its bridge already keeps an
    inline completion, and `start` tail-calls it once `stdexec::start`
    has returned.

79. **Everything passes, and costs the same in copies, moves and
    frames.** The checks in all four destination designs with receivers
    stored and inlined, the reduced build, `checks_extra` (threads, forks
    on their own strands, a stop request, the P4014R2 examples) and
    `adapt_bench`. Every scenario's key and value copies and moves, frame
    bytes, slabs and heap allocations match VARIANT's exactly.

80. **The machine stack is flat on the way in as well as out** (bytes
    per pass-through layer, between depths 1, 8 and 40, `stack_depth.cpp`):

    | | VARIANT | TAIL |
    |---|---|---|
    | The slice, on the way in | 96 | 0 |
    | … reduced (46) | 48 | 0 |
    | … at `-O0` | 560 | 0 |
    | The slice, on the way out | 0 | 0 |

    With this GCC as with GCC 13, an entry point's call of the next isn't
    a sibling call in VARIANT (62); TAIL makes it one by guarantee. Clang
    already did it unasked (62).

81. **A call costs a few instructions less, with the same indirect
    branches.** Instructions and indirect branches per call, `CHAIN`,
    receivers stored:

    | Scenario | VARIANT | TAIL | reduced: VARIANT | reduced: TAIL |
    |---|---|---|---|---|
    | `get_hit` | 326 / 7 | 324 / 7 | 308 / 7 | 297 / 7 |
    | `get_miss` | 580 / 13 | 529 / 13 | 472 / 11 | 453 / 11 |
    | `tier_secondary` | 744 / 18 | 727 / 18 | 616 / 15 | 598 / 15 |
    | `pass1_value` | 479 / 11 | 464 / 11 | 401 / 10 | 385 / 10 |
    | `pass8_value` | 1,515 / 39 | 1,479 / 39 | 1,073 / 31 | 1,036 / 31 |
    | `pass40_value` | 6,624 / 167 | 6,492 / 167 | 4,518 / 127 | 4,385 / 127 |
    | `generic_then` | 230 / 4 | 210 / 4 | 230 / 4 | 210 / 4 |

    Every scenario is cheaper or equal, in every design measured (`CHAIN`
    and `RECORD`, stored and inlined): by 0 to 53 instructions a call,
    about 3 of them per layer (a layer is 148 against 145 instructions,
    96 against 93 reduced) and about 12 a call besides, which the root's
    loop no longer spends (reading). Indirect branches per call are the same except in
    two scenarios (`tier_get_secondary` one fewer, the reduced
    `five_value` one more). Reduced with `RECORD`, a layer has two
    indirect branches in both modes: tail calls keep the floor reading 10
    found, and don't lower it. A tail call turns an indirect call and its return
    into an indirect jump; the indirection is the erasure's.

82. **In time it's as fast or faster** (`time.sh`, two runs each, best of
    seven, ns per call): `pass40_value` 817 and 955 against 1,155 and
    1,219; `pass8_value` 148 and 150 against 162 and 166; `get_miss` 49
    and 61 against 58 and 58; the others within the VM's noise. Reading,
    not measured: VARIANT's 40 layers nest 3.8 KB of calls on the way in
    and return through them, more returns than a processor's return-address
    stack predicts, and TAIL makes no returns.

83. **Statically composed code builds several times faster and makes a
    fraction of the code.** `build_time.cpp`'s chain of `then`s whose
    functions may throw, so that two outcomes meet at every level, no
    firewall unless shown (build seconds, bytes of the chain's code,
    instructions and indirect branches per run):

    | Depth | VARIANT | VARIANT, `erase_handles` every 4 | TAIL |
    |---|---|---|---|
    | 8 | 3.9 s, 1,822 B, 97 / 0 | 3.6 s, 1,745 B, 136 / 2 | 3.4 s, 548 B, 42 / 0 |
    | 16 | 7.2 s, 3,885 B, 168 / 0 | 4.6 s, 3,394 B, 244 / 4 | 5.7 s, 790 B, 58 / 0 |
    | 32 | 98 s, 8,440 B, 311 / 0 | 10.3 s, 2,043 B, 460 / 8 | 16.2 s, 1,116 B, 90 / 0 |
    | 64 | stopped after 19 min | 70 s, 1,454 B, 892 / 16 | 100 s, 3,281 B, 360 / 0 |

    One run each, on a VM shared with nothing else while it ran. No
    handle type threads through the chain in TAIL, so nothing grows with
    depth but the code itself; at depth 64 GCC stops inlining part of it
    (360 instructions). This is `typed-handle/`'s finding 40 at scale.

84. **The stores' object code is 1.2% to 1.5% larger** (`stores.cpp`
    without the yardstick: 31,418 B against 30,960 stored, 30,823 against
    30,444 inlined): the static functions of parts duplicate a little of
    the bodies they stand for.

## Reading

1. **The decision tree's third step comes out "yes": 4A.** Chaining
   destination functions through pass-through layers is within noise of
   loading a pointer, in instructions and in time, at least to a depth of
   8 here. "Resolving once, up front", the form the tree expected to make
   4A competitive, turns out to be unnecessary and is a loss. A frame
   that already knows where its result goes (a returned local, saved when
   it comes into existence) loads it, and that's a frame's own choice
   behind 4A's ABI, as the hand-off argued. 4A also keeps the smallest
   record and frames. Its price is one indirect call per layer a payload
   crosses. That stays cheap only while indirect calls are cheap, so the
   tree's per-platform caveat (CFI, retpolines) stands and wasn't
   measured.
2. **W-161 comes out `start`.** On cost, allocating at `start` saved an
   indirect call per erased call. More decisively, it's what lets the
   callee push only what it keeps, which took a cache hit's frame from
   136 B to nothing. The case against (allocation failure as a completion,
   P4223 §9) is semantic, and the slice doesn't test it.
3. **What makes an erased call expensive isn't the destination design.**
   The rows differ by a few percent, while a layer costs about 110
   instructions more than a synchronous call with GCC (150 with Clang).
   About 30 of those are the argument's second move and dead strings
   (W-145, arguments in place across the interface, is the question
   there). The rest is the protocol itself: the entry call, the
   destination lookup, the resume function, and the handle passing
   between them.
4. **A receiver that crosses `function`'s erasure should fit in two
   registers.** That's an inference from 15: on x86-64 a larger one
   travels through memory, where a compiler's copy pattern can cost a
   stall per call. The prototype avoids the crossing by inlining. A real
   ABI could also choose a two-word callee receiver, the record and the
   async stack. `OUT` needs a third word.
5. **VARIANT against TYPED is a question about composed code, and the
   firewall answers its build-time objection.** Behind `function`s the
   modes are the same. In composed code, VARIANT's build time is the
   cost, and `erase_handles` contains it for one indirect call per
   crossing. TYPED offers no such trade: it erases at every merge.
6. **Inlined receivers are worth having, and decide nothing between the
   designs.** They take 6% out of every waiting frame and 2 to 5
   instructions out of every layer, in all four designs alike, so 1 (4A)
   stands. With 4A, `fn_receiver` needs no `out`, which leaves the record
   and the async stack: the two-word receiver 4 asks for. Whether the async stack
   belongs in the receiver or behind the record is still open.
7. **The slice closes most of the distance between C++26 and a
   synchronous call, and what's left is about two synchronous calls'
   worth on top of one.** With GCC a `task` or `function`
   layer costs 470 to 880 instructions more than a synchronous one, and
   the slice's 109 more, so it removes 77% to 88% of the excess (Clang:
   51% to 81%). The comparison flatters the slice in one way and the
   baselines in another. The slice's bodies are lowered by hand, under
   rules a compiler doesn't implement yet, while the baselines are
   compiled code from a library that has had no tuning for this. And the
   baselines' root keeps nothing. The findings that don't depend on
   either are structural: results move twice a layer there and never
   here, a typed error is an exception to a coroutine, and a `task` frame
   is nearly three times the size.
8. **About half of a layer's 109 extra instructions look removable.** (Since
   tried: 46 to 50 bear the estimate out.) The liveness flags (10) are the prototype's: a lowered
   body knows which of its awaited calls is alive, as it knows its
   suspension point. Arguments in place (question 10) would remove one of
   the key's two moves and a destruction, about 30. An entry that takes
   the arguments directly, in place of a virtual function that only
   builds a `function`, would remove that function's 6 other
   instructions and one of the layer's two indirect calls with its
   set-up, 10 to 14 in all (W-150). That leaves the async stack's 23 and
   the protocol's 24. Of the stack's, popping checks that the mark is in
   the current slab and reaches the stack through the receiver, and pushing
   aligns and checks for room. Of the protocol's, the destination lookup
   is `CHAIN`'s price, and the root's loop is the price of a completion
   returning a handle. An estimate, then: a layer at about 110 to 120
   instructions and 3 indirect branches without touching the async stack
   or the protocol, against the synchronous 59 and 1. Problem statements
   §3.2's one dispatch isn't in reach of these removals: two of the three
   extra indirect branches are the protocol's.

9. **Reporting a failed allocation as a completion costs about what
   exceptions cost synchronous code, and allocating in `start` changes
   what has run when it's reported.** Neither design executes anything to
   speak of for a failure that doesn't happen. In object code the slice's
   whole path is 14% to 17%, the synchronous code's exceptions 16%, and
   today's `function` 21% to 24%. So cost doesn't separate the designs.
   What does is 42: with frames allocated as each callee starts, the
   layers above a failure have already run, where a chain connected up
   front fails before any of it does. That holds today only for a callee
   written as one eager chain (33), and a body that calls from
   `let_value` already reports the failure after it has started. Whether
   losing it for eager chains is acceptable is a judgment the slice
   doesn't make.

10. **What's left of a layer is the async stack and the protocol, and the
    indirect branch that can't be removed by trimming is the resume.**
    Reduced, a layer is 103 to 111 instructions with GCC against 59. The
    remainder is about what 34 gave the async stack (23) and the
    protocol's own steps (24). Of the indirect branches, the direct entry
    removes `submit` and 3A would remove the destination lookup, so the
    floor of this protocol is two a layer: the call in and the resume out.
    The synchronous layer's count of one has no entry for its way out,
    because Callgrind doesn't count a return as an indirect branch, though
    it's an indirect jump that the processor predicts with a stack of its
    own. So problem statements §3.2's "one dispatch" is met on the way in
    and not on the way out: a completion returns its caller's resume
    function to a loop, which jumps to it through a register. Whether that
    jump predicts as well as a return isn't something instruction counts
    show, and the VM has no counters (inference throughout).

11. **For direct-style code the `connect` cell buys one frame's worth of
    "nothing has run yet".** 55 and 56 say where the three cells differ: a
    body's callees are connected while it runs, so allocation in `connect`
    is up-front allocation only for the outermost call's own frame and for
    chains written as functions returning `function`s. P4223R2's guarantee
    that a chain fails before any of it runs is a property of that eager
    style, which a coroutine or a `let_value` body already gives up today
    (33). So the semantic change in moving allocation to `start` falls on
    eager chains alone, and the price of keeping `connect` is paid by
    every call (57). What an eager chain loses can be had another way: a
    capped strand that reports, sized before the call (58), fails before
    anything runs if the caller reserves first. Reserving isn't built
    (inference, apart from the citations).

12. **Who chooses and how it's reported separate cleanly, and the
    reporting channel is the smaller question.** The policy build costs
    nothing over a fixed one (58), so the caller's choice is free once any
    reporting path exists. Among the paths, the measured differences are
    small: 13% to 19% of code, 0 to 6 instructions a layer (the table
    above). What separates them isn't cost. A completion is seen by every
    algorithm between the failure and the root, and four bodies got it
    wrong when it appeared (39); `abandon` is seen by none, and needs an
    answer for `when_all` that doesn't exist (51).

13. **4A's price is real on a platform with retpolines, and the ruling for
    4A was made without that number.** 1 said 4A stays cheap only while
    indirect calls are cheap. 59 puts a figure on it: a quarter to a third
    more time than 3A, at every depth and shape measured. Three things
    bear on what to do with it. Retpolines are a mitigation that current
    processors mostly replace with hardware (eIBRS, which leaves indirect
    branches predicted), so the platforms that pay this are older or
    deliberately conservative ones; that's general knowledge, not
    something measured here. The constraint on the designs was one ABI
    per platform, and a platform that pays for indirect calls could
    choose 3A. And 4A's lookup happens once per payload per layer, so a
    caller that knows where its result goes (a returned local) could pass
    the address instead of a function, behind the same table: that mixed
    form isn't built.

14. **Tail calls do the handle's job across `function` at no cost, and
    shrink VARIANT's build-time problem, but remove no indirect branch.**
    Everything the returned handle bought is kept (79, 80), a call gets a
    little cheaper (81), and statically composed code stops carrying
    handle types (83), which is what `erase_handles` (19, 20) and the
    choice of VARIANT over TYPED (question 4) were working around; at
    depth 64 a firewall still builds faster. The
    floor of two indirect branches a layer is the erasure's, not the
    protocol's way back, so R10's question about the way out becomes one
    about an indirect jump rather than a return to a loop. The obstacles
    are all of one kind: something local would cross the tail call, the
    sender, a body run on the machine stack, a receiver (78). A compiler
    lowering bodies (D4471) would produce the static functions of parts
    as mechanically as it produces the bodies; for a sender written by
    hand they're a new rule to learn. Not shown: any compiler but GCC
    with Robert's commit, any target but x86-64, or what happens when
    generic code meets a receiver that isn't `tail_callable` (see
    `typed-handle/`'s README) (inference throughout).

## What it doesn't show

- A `task` whose awaits avoid exceptions for typed errors, by adapting
  each awaited sender to a value first. The `task` baseline is the natural
  source, and its error paths are exceptions.
- The baselines with the five-completion functions, the immovable value
  and the deferred leaf.
- An `abandon` shared between frames, or through `when_all` and the other
  algorithms (54).
- A `function` that names its frame allocator, and a caller that changes
  the allocator for part of a call (58).
- The ways of reporting crossed with one another (a `push` that returns
  null with `abandon`, say), and the `connect` cells in any destination
  design but `CHAIN` or with the direct entry.
- An adapted C++26 sender that's given the environment, or one that
  completes later than its `start` in the counts (69).
- A receiver other than `then`'s customizing the completion function
  (67).
- A compiler. Every body is lowered by hand, and says itself that it's
  dead at completion.
- A `function` whose arguments are constructed in place (W-145 proper):
  47's figure is for parameters taken by reference.
- Forks as a design: `own_strand` is applied by hand (76). No detached
  work, no async scope, and no cost of a fork or of a hop between threads.
- P4014R2's other examples (question 12).
- An async stack that keeps a slab rather than
  allocating one per deep call.
- Code size of the bodies, MSVC, other architectures, Clang's CFI with LTO,
  and a machine that isn't a shared VM.
- TAIL mode with Clang (which has no tail returns), under sanitizers, with
  any of the switches for a failed push, allocation in `connect` or the
  defaulted completion function, or with `erase_handles` (78).
