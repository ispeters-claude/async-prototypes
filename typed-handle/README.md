# Typed operation handles (2026-11-22; generalized 2026-11-23; asynchronous completion and adaptors 2026-11-27; tail returns 2026-12-01)

D4481's `operation_handle` is one erased type: whatever `start` or a
completion hands back to be run next. This experiment adds a typed handle
beside it, by analogy with `coroutine_handle<Promise>` and
`coroutine_handle<>`:

- `operation_handle<Op>` starts an operation state: it holds `Op*` and,
  when run, calls `op->start()`.
- `operation_handle<R, Tag(Args...)>` completes a receiver of type `R` with
  that signature. It holds a `void*` to the operation that contains the
  receiver, and when run calls `R`'s private `resume<Sig>` on it. The
  receiver itself is never copied: the standard doesn't require receivers to
  be copyable, and the child that holds one may be gone by the time the
  handle runs. The pair is what `how` says in the erased form, lifted from
  values into types.
- `operation_handle<R, Op>` is what a receiver of type `R`, contained in an
  operation of type `Op`, derives from: a handle whose completion hasn't
  been chosen. It holds the `Op*`, and its `complete<Sig>()` returns the
  handle for `Sig` without running anything; only it turns that handle's
  `void*` back into an `Op*`. A receiver writes `resume`, `destination` and
  `get_env`, never `complete`, so it can't do its operation's work before
  the child has returned. Which two-argument form is meant follows from
  whether the second argument is a function type, so `Op` needs no
  constraint, and may be incomplete, as it is for a receiver defined inside
  its operation.
- `operation_handle<>` is the erased form: two words, a function and a data
  pointer. Every typed handle converts to it implicitly, since every typed
  handle is one pointer to an operation state.
- `no_operation` is the typed "nothing to run".

Because the type of a typed handle names the code it runs, a chain of them
can be followed, and inlined, at compile time. The question was whether that
gives the stack safety of deferring every transfer of control without the
cost of erasing every one, and whether the types stay manageable, which
Robert Leahy found they didn't on his `trampoline_20260511` stdexec branch.

The algorithms handle any completion signatures the standard allows for
them: zero or several values per completion, references, several value
completions, any error types, and completion signatures that depend on the
environment. "What generality cost" below compares them with this
experiment's earlier, single-value versions (commit 524c718).

Everything under "Observed" was run or measured. "Reading" is inference.

## Files

| File | What |
|---|---|
| `handle.hpp` | The handles, following a chain at compile time (`settle`), running a loop of known types as a loop, the driver (`run`), common types, `either`, and the four modes |
| `payload.hpp` | What a completion carries and where it is constructed; signature lists; originating a completion (`set_value`, `set_error`, `set_stopped`) |
| `env.hpp` | Environments, and stdexec's stop tokens, sources and callbacks |
| `sched.hpp` | Asynchronous completion: a queue of erased handles, `run_loop`, `thread_pool`, their scheduler, `schedule`, `continues_on`, `starts_on`, `on`, `sync_wait` |
| `algos.hpp` | `just`, `just_error`, `just_stopped`, `just_unless_stopped`; `then`, `upon_error`, `upon_stopped`; `let_value`, `let_error`, `let_stopped`; `when_all` of any number of children; `repeat_until` (stdexec's, not the standard's); `bulk`; `into_variant`; an erased boundary; a root. Every sender factory forwards its arguments into the sender, as stdexec's do, so each costs one move or copy per argument. Written once for every mode |
| `checks.cpp` | Results, errors, references, several values and value completions, every channel of `then` and `let`, `when_all`, stopping, a loop's stack depth, completion signatures, which handle types come back, many outcomes meeting (a five-way `when_all` arrival, a 257-way `choice`), a payload that throws part-way, completion on other threads (`sync_wait`, a pool, stop requested from another thread), and the adaptors in `sched.hpp`, `bulk` and `into_variant` |
| `remote.hpp`, `remote.cpp` | Callees compiled in their own translation unit, behind an erased boundary: each declares its completion signatures, its operation's size and alignment, and `connect`, `start` and `destroy` entry points |
| `bench.cpp`, `cg.sh` | Scenarios, and instruction counts under Callgrind |
| `predict.sh` | Wall-clock time and simulated mispredictions for completions that go one way or the other unpredictably |

## Five modes

Each program is built with one `TH_MODE`. In the first four, only `later()`
and `start_later()` in `handle.hpp`, which defer a delivery from inside
another, the common type of two handles, and one named return type in
`repeat_until` (see 10 below) depend on it. TAIL, added later, needs a
compiler with tail returns and touches more; see "Tail returns" below.

| Mode | A delivery from inside another | Where two outcomes meet |
|---|---|---|
| `EAGER` (0) | is a plain call, nesting as C++26 does; the closest to `tony/`'s C++29 column, which erases only at boundaries | — |
| `ERASED` (1) | returns `operation_handle<>` | erased |
| `TYPED` (2) | returns the typed handle | erased |
| `VARIANT` (3) | returns the typed handle | a `choice<Hs...>` of every typed handle that can come back, with an index |
| `TAIL` (4) | is a guaranteed tail call (`[[gnu::tail_return]]`); otherwise as EAGER | each branch makes its own tail call |

## Completions and their payloads

Values never travel with a handle. A completion `Tag(As...)` is delivered in
two steps: its payload is constructed at the receiver's destination for that
signature, then the completion is delivered. So a completion handle is only
a pointer to the operation that contains the receiver, with the receiver's
type and the signature naming the code to run.

| Signature | Payload at the destination |
|---|---|
| `Tag()` | nothing; there is no destination |
| `Tag(A)` | an `A` |
| `Tag(T&)`, `Tag(T&&)` | a `T*` |
| `Tag(A, B, ...)` | `values<A, B, ...>`, one aggregate per signature (D4471's unnamed aggregate), each element as above and constructed in place on its own |

The consumer gets the arguments back in their declared value categories (an
`A` as `A&&`, a `T&` as `T&`). Senders compute their completion signatures
with a static `get_completion_signatures<Env>()`, as `stdexec::
completion_signatures` lists, using `exec::transform_completion_signatures`
and `exec::concat_completion_signatures` from stdexec 30acdb0, the commit
`tony/` uses. Nothing else of stdexec is used.

## Building

`cmake --workflow --preset gcc-debug` builds and runs everything with the
rest of the repository; `ctest -R typed_handle` runs just these. By hand,
with `$STDEXEC` stdexec's `include` directory at 30acdb0:

```sh
for m in 0 1 2 3; do
  g++ -std=c++23 -isystem "$STDEXEC" -fsanitize=address,undefined \
    -DTH_MODE=$m checks.cpp remote.cpp -o c$m && ./c$m
done
./cg.sh g++ 1000; ./cg.sh clang++ 1000   # STDEXEC defaults to a preset's copy
```

Measured with GCC 13.3 and Clang 18.1 at `-O2`, statically linked, x86-64.
The checks also ran under ASan and UBSan with GCC, at `-O2` with both
compilers, and in the `gcc-debug` and `llvm-release` presets. Since
asynchronous completion was added they also run under ThreadSanitizer
(`-fsanitize=thread`, GCC, every mode), and all 69 `typed_handle` tests
pass in the `gcc-debug` preset; the `llvm-debug` preset wasn't run, since
the sandbox's Clang has no sanitizer runtimes.

## Observed

### Starting and completing are one family

`repeat_until` restarts its child by returning
`operation_handle<child_op>` from its receiver's completion: a
deferred start, not a custom edge. Robert's branch needed a dedicated
`__start_again` continuation for this. `let_value` (and `let_error`,
`let_stopped`) starts its second child the same way. No algorithm here
needed a handle other than starting an operation or completing a receiver.

### Instructions per run

Callgrind, the difference between 1000 and 3000 runs; for `repeat`, per
iteration of a 1000- and a 3000-iteration loop. "Indirect" is indirect
branches beyond the one with which `bench` calls each scenario. Every
scenario completes inline.

| Scenario | EAGER | ERASED | TYPED | VARIANT | Indirect: E / Er / T / V |
|---|---|---|---|---|---|
| `chain4`: four `then`s that can't throw | 9 / 8 | 86 / 73 | 9 / 8 | 9 / 8 | 0 / 4 / 0 / 0 |
| `chain4_throwing`: four `then`s that may throw | 51 / 35 | 154 / 108 | 135 / 100 | 67 / 29 | 0 / 4 / 3–4 / 0 |
| `let`: `let_value` starting a `just` | 17 / 8 | 75 / 61 | 17 / 8 | 17 / 8 | 0 / 3 / 0 / 0 |
| `both`: `when_all` of two `then`s | 72 / 59 | 122 / 104 | 82 / 75 | 89 / 59 | 0 / 3 / 1 / 0 |
| `boundary`: `then` around an erased boundary around `then` | 70 / 58 | 85 / 71 | 70 / 58 | 70 / 58 | 2 / 4 / 2 / 2 |
| `repeat`: per iteration | 11 / 34 | 45 / 43 | 29 / 31 | 26 / 24 | 0 / 3 / 1 / 0 |

Each cell is GCC / Clang. In the indirect column, where GCC and Clang differ
the cell gives a range, GCC's count first.

1. **A typed chain costs what nesting costs.** Where only one outcome is
   possible, TYPED and VARIANT compile to the same instruction counts as
   EAGER, with no indirect calls: `chain4` and `let` cost the same in every
   mode but ERASED.
2. **Erasing every delivery is expensive:** ERASED runs from 1.2 times
   (`boundary`) to nearly 10 times (`chain4`) EAGER's instructions, with one
   indirect call per hop.
3. **Erasing where outcomes meet is nearly as expensive, on the path that
   is taken.** A `then` whose function may throw has two outcomes, so in
   TYPED mode its completion is erased. Nothing throws in `chain4_throwing`,
   yet it costs 135 / 100 instructions against EAGER's 51 / 35. The type is
   erased whichever outcome happens, so the common path pays too. (Before
   measuring, Claude had expected this cost to be small because the error
   side is cold. It isn't.)
4. **A choice recovers it with Clang, and most of it with GCC.** In
   VARIANT mode the same completion is `choice<value handle, error handle>`,
   and following it branches on an index, each branch carrying on at compile
   time: `chain4_throwing` is 29 with Clang (EAGER 35) and 67 with GCC
   (EAGER 51), with no indirect calls. `choice` is a hand-written tagged
   union; with `std::variant` as its storage, GCC did worse (measured on the
   earlier version). The rest of GCC's gap is unexplained.
5. **A loop of known types runs as a loop.** When following a chain reaches
   a typed handle whose own chain can come back to it (a type-level check,
   `is_loop_head` in `handle.hpp`), the driver runs that handle in a `for`
   loop: each trip follows the chain from it at compile time and stops when
   the chain is back at it, and only leaving the loop is erased. This is
   Lewis Baker's `resume_continuation` in `continuation.hpp`, applied to
   typed handles. It needs the loop's branch to be typed: in VARIANT mode
   `repeat_until`'s completion is a `choice` of ending and restarting, so the
   whole cycle is known, and an iteration costs 26 / 24 instructions with no
   indirect call. In TYPED mode the branch is erased, so there is no typed
   cycle to find; an iteration costs 29 / 31 with one indirect call. Nesting
   costs 11 with GCC, which turns its recursion into a sibling call, and 34
   with Clang, which doesn't (see 8).
6. **An erased boundary costs about the same in TYPED and VARIANT as in
   EAGER:** the two indirect calls are the boundary's own (the record's
   destination function, and its resume function for the completion that
   happened; the callee's start is a direct call to a `noinline` entry).
   ERASED adds three. With the callee compiled separately the count is
   the same (28).
7. **`when_all`'s fan-in is a merge.** Its `arrive` has several outcomes
   (nothing yet, values, stopped, an error), so in TYPED mode it returns an
   erased handle: one indirect call per `when_all`, with both compilers. In
   VARIANT mode it is a `choice` of all of them. (In
   the earlier version GCC removed that indirect call; it no longer does.)

### The stack

`repeat_until` counting to 10 and to 1000, measuring the extent of the
machine stack from inside the loop's body:

| Build | EAGER | ERASED | TYPED | VARIANT |
|---|---|---|---|---|
| `-O0`, ASan and UBSan (GCC) | 10,656 B; 1,182,816 B | 0 B; 0 B | 976 B; 976 B | 0 B; 0 B |
| `-O0` (Clang) | 7,488 B; 831,168 B | 0 B; 0 B | 816 B; 816 B | 0 B; 0 B |
| `-O2`, at 1000 (GCC / Clang) | 32 B / 47,952 B | 0 B / 0 B | 32 B / 32 B | 0 B / 0 B |

8. **Deferring bounds the stack; nesting bounds it only when the optimizer
   turns the nested calls into tail calls.** At `-O2` GCC made EAGER's
   restart a sibling call, so its stack stayed flat; Clang didn't, and its
   stack grew by about 48 bytes per iteration (the earlier version's Clang
   build did make it a sibling call). At `-O0` it grew by about 1.2 KB per
   iteration with GCC and 830 bytes with Clang. The deferred modes' extent
   doesn't depend on the number of iterations in any build, and can't: every
   hop returns a handle to the driver before the next one runs, so the depth
   is bounded by one hop's chain, which following stops at the first type
   already seen. Optimization and sanitizers change the size of that bound,
   not whether there is one. (Reading: TYPED's constant extent is the
   difference between the first iteration, which runs inside the driver's
   compile-time chain from `start`, and the rest, which run from its loop.
   Not checked. In VARIANT mode every iteration runs from the static loop.)

### Types

9. **The types stay small.** A typed handle is one pointer. A `choice` is
   one alternative's storage plus an index, a byte up to 256 alternatives, so
   a `choice` of one-pointer handles is two words however many there are
   (checked for 257). The common type of two different typed handles is
   erased (TYPED) or a `choice` (VARIANT), so no algorithm threads an open set
   of continuation types through its branches, as Robert's branch had to:
   the alternatives are the outcomes of one place where outcomes meet, which
   its completion signatures bound. `when_all` with errors of three types
   arrives in one of five ways, and in VARIANT mode that's a five-way
   `choice`.
10. **Typed handles break return-type deduction cycles; nesting doesn't.**
    In EAGER mode `repeat_until`'s `again()` can't deduce its own return type,
    because a restart nests a call that ends in `again()`; it has to be named
    (`again_t` in `algos.hpp`). In the other modes `auto` works, because the
    restart is a handle type named without deducing what running it returns.
    A compile-fail test (`typed_handle.deduced.0`) checks the first, and
    three programs that must compile (`deduced.1` to `deduced.3`) the
    second. The same holds one level up: in EAGER mode a `then` around a
    `repeat_until` whose child is scheduled can't be compiled, because the
    loop's completion type needs the `then`'s while the `then` is still
    incomplete. GCC diagnoses it; Clang 18 crashes. The other modes compile
    it.
11. **A `choice` needs no limit on its alternatives; what it costs is
    compile time.** The first version capped a `choice` at four alternatives
    (`TH_MAX_CHOICE`) and erased beyond that; nothing recorded why four. No
    check or scenario here reached the cap: lifting it left every mode's code
    unchanged with Clang, and with GCC changed only VARIANT's block layout,
    with the same instruction and indirect-branch counts in every scenario.
    The limits left are the compilers':
    - *Fold expressions.* Clang refuses a fold over more than 256 operands
      by default, so lookups in a pack of alternatives go through an array
      instead (`pack_index`, `any_of` and `all_of` in `handle.hpp`).
    - *Instantiation depth.* `visit` halves its range at each step, so its
      depth grows with the logarithm of the number of alternatives.
      `common_handle_t` still folds its arguments one at a time, so one
      `common_handle_t` naming about 900 handles exceeds GCC's default depth
      (failed at 1,000). An algorithm names a few.
    - *Compile time,* measured by compiling `checks.cpp` in VARIANT mode with
      a `choice` of N typed handles, each converted into it once and all
      settled in one function (GCC 13.3 / Clang 18.1, one run each):

      | N | Front end only | `-O2` |
      |---|---|---|
      | 2 | 1.7 / 2.4 s | 4.1 / 4.2 s |
      | 100 | 2.3 / 2.7 s | 5.3 / 6.1 s |
      | 200 | 3.3 / 5.6 s | 8.8 / 8.4 s |
      | 400 | 12.5 / 19.5 s | 35.6 / 25.5 s |

      It grows faster than the square of N. Forming the 400-way type took
      about a second; most of the rest was converting each handle into it,
      whose constraint and index each look through all N alternatives.
      Finding the index by deduction from base classes tagged with their
      positions saved about a third at N = 400 and was left out. Settling
      the same N-way `choice` at N call sites, where each is inlined, costs
      N × N branches to compile: an earlier version of the check took 150 s
      with GCC at N = 300.

### Environments and stop tokens

Receivers forward their parent's environment through `get_env()`;
`when_all` gives its children its own stop token and, when the parent's
token can be stopped, forwards a stop request with a callback registered on
it; the erased boundary forwards the stop token, and only that query,
through a function in the record's table. `just_unless_stopped` is a leaf
that asks its stop token, completing stopped if stop has been requested; it
declares `set_stopped_t()` only if its environment's token can be stopped.
Each `_checked` scenario is its namesake with that leaf, under a root whose
`inplace_stop_source` is never stopped; `both_live` is `both` under that
root, with leaves that don't ask. Same measurements as above.

| Scenario | EAGER | ERASED | TYPED | VARIANT | Indirect: E / Er / T / V |
|---|---|---|---|---|---|
| `chain4_unstoppable`: `chain4`'s leaf asks, but there is no token | 9 / 8 | 86 / 73 | 9 / 8 | 9 / 8 | 0 / 4 / 0 / 0 |
| `chain4_checked` | 42 / 43 | 92 / 82 | 55 / 55 | 47 / 43 | 0 / 5 / 1 / 0 |
| `both_live` | 155 / 163 | 207 / 206 | 165 / 179 | 157 / 163 | 0 / 3 / 1 / 0 |
| `both_checked` | 164 / 174 | 216 / 219 | 209 / 208 | 174 / 174 | 0 / 3–5 / 1–3 / 0 |
| `boundary_checked` | 99 / 84 | 116 / 96 | 109 / 90 | 103 / 84 | 3 / 5 / 4 / 3 |
| `repeat_checked`: per iteration | 31.5 / 40 | 54 / 52 | 47 / 46 | 38 / 33 | 0 / 3 / 2 / 0 |

12. **Forwarding environments costs nothing where nothing asks.** A leaf
    that asks a token which can't be stopped compiles to `just`:
    `chain4_unstoppable` costs what `chain4` does, because
    `never_stop_token::stop_possible()` is a constant. (When environments
    were added, the only scenario whose counts changed was `both`, by 3 or 4
    instructions: `when_all` constructs a stop source of its own even under
    a parent that can't be stopped.)
13. **Every leaf that can be stopped is a place where outcomes meet.** Asking
    a live token adds 33 / 35 instructions to `chain4` in EAGER mode. In TYPED
    mode the leaf's branch (stopped, or a value) is erased: +46 / +47 and an
    indirect call. In VARIANT mode it's a `choice`: +38 / +35, no indirect
    call. So stop tokens make points 3 and 4 above matter more, not less.
14. **Forwarding a parent's stop into `when_all` costs more than the rest of
    `when_all`:** 68 to 104 instructions (`both_live` against `both`), in
    every mode, for registering and deregistering one callback with
    stdexec's `inplace_stop_source`. The leaves' own checks then add only 9
    to 44 more (`both_checked`). (With the simplified stop source this
    experiment first used, forwarding cost 59 to 84.)
15. **Across the erased boundary the stop token costs one indirect call,**
    the query function in the record's table, and 29 / 26 instructions in
    EAGER mode (`boundary_checked` against `boundary`).
16. **A loop that asks every iteration** costs 12 / 9 more per iteration in
    VARIANT mode, where the static loop still runs with no indirect call,
    and 18 / 15 in TYPED mode, with a second indirect call per iteration.
17. **Completions run against operation states, so receivers can be
    anything.** A completion handle points at the operation that contains
    the receiver, so its erased form is always `{function, op*}`, whatever
    the receiver holds. The root's receiver is move-only, and every
    algorithm moves the receiver it's given, so the checks would fail to
    compile if anything copied one; calling a receiver's `resume` from
    outside fails too. Two earlier versions differed. The first copied the
    receiver into the handle, which required receivers to be trivially
    copyable and one pointer wide, so the root kept its stop token in its
    state for that reason (it still does, now because that's where its
    completions run). The second had each receiver publish its operation's
    type and address and write a static `complete`, which did the work, so
    `later` had to build every handle from outside the receiver; that
    changed no indirect-branch count and moved instruction counts by -10 to
    +2. Having receivers derive from `operation_handle<R, Op>` changed
    nothing in TYPED or VARIANT mode. In ERASED mode it saved a trip
    through the driver at the erased boundary (`boundary`, 93 / 78 to
    85 / 71 instructions, one fewer indirect call): `later` used to wrap
    even the boundary's receiver, whose handle is already erased, in a
    thunk that only returned it, and now asks the receiver for its handle
    first, and erasing an erased handle changes nothing. The tables above
    are current.

### What generality cost

Against this experiment's earlier versions, in which each sender had one
value type, `then`'s function returned a value, errors were
`exception_ptr`, and `when_all` had two children:

18. **Lines.** `algos.hpp` grew from 734 to 1,192 lines; the new
    `payload.hpp` is 406 (signature lists, payloads, and originating
    completions); `handle.hpp` shrank from 527 to 510 (its completion
    helpers moved). By algorithm, counting each family once:

    | Algorithm | Before | After | Grew by |
    |---|---|---|---|
    | `just` (now with `just_error`, `just_stopped`) | 21 | 27 | multiple values; a throwing move becomes an error |
    | `then` (with `upon_error`, `upon_stopped`) | 69 | 77 | `void` and reference results; any channel |
    | `let_value` (with `let_error`, `let_stopped`) | 89 | 133 | a second operation per value completion; copying references; a destructor that must know which |
    | `when_all` | 126 | 285, plus 47 computing its signatures | any number of children; staging values that can't go straight in; every error type; destroying errors not handed on |
    | `repeat_until` | 96 | 100 | any value convertible to `bool` |
    | erased boundary | 44 | 53 | a table built from any signature list |

    Before building it, Claude estimated about 200 lines of signature
    machinery and `algos.hpp` roughly doubling.
19. **Compile time:** `bench.cpp` at `-O2` went from 1.7 s to 1.9 s with GCC
    and from 1.8 s to 2.7 s with Clang (one run each; Reading: mostly
    stdexec's headers).
20. **Run time didn't get worse, mostly.** Of the scenarios measured before,
    most cost the same or fewer instructions now; GCC's `let` went from 9 to 17 and its
    EAGER `chain4_throwing` from 42 to 51, and Clang's EAGER `repeat` from
    24 to 34 per iteration, because Clang stopped turning its recursion into
    a sibling call. (Reading: the general versions keep payloads in storage
    that the arriving completion identifies, with no engaged flag, where the
    earlier versions wrote one; the drop wasn't isolated.)
21. **Where the destination decisions showed:**
    - *One aggregate per signature:* `when_all` constructs a child's single
      non-reference value straight into its result, but a child with several
      values or a reference stages them and moves or copies them in when all
      have succeeded, as C++26's `when_all` copies. One destination per
      argument would have let every child's values go straight in. (The extra
      move isn't measured.)
    - *Pointers for references:* nothing needs a path of its own, except
      where a value must outlive its producer: `let_value` copies before its
      first child goes, `when_all` when all have succeeded.
    - *The completion says which payload is there,* so `then`,
      `repeat_until` and `when_all` keep no index for it while delivering.
      Destruction outside any completion still needs one: `let_value`'s
      destructor (which second operation, which kept arguments) and the
      root's.

### Asynchronous completion

`sched.hpp` adds a queue of erased handles, drained by a `run_loop` on the
thread that calls `run()` or by a `thread_pool`'s threads; `schedule()`,
whose operation pushes itself and returns `no_operation`; `continues_on`,
`starts_on` and `on`; and `sync_wait()`. Whoever drains a queue runs each
handle with `run()`, so a typed chain still runs inline from there.

22. **A trip through a queue costs the same in every mode, and most of
    what an iteration costs.** `scheduled` is a `repeat_until` each of whose
    iterations is scheduled on a `run_loop`, drained on the same thread:

    | | EAGER | ERASED | TYPED | VARIANT |
    |---|---|---|---|---|
    | `scheduled`: per iteration | 234 / 255 | 267 / 282 | 251 / 270 | 243 / 255 |
    | Indirect | 1 | 4 | 2 | 1 |

    The queue, its mutex and condition variable, accounts for 217 to 239
    instructions of each iteration (the difference from `repeat`); the modes
    differ by at most 33 on top, as they do without the queue. The one indirect call
    in EAGER and VARIANT is the queue's handle.
23. **Nothing nests across a queue, in any mode.** `start` returns once the
    operation is queued, so a loop that restarts through a scheduler doesn't
    grow the stack even in EAGER mode; only what runs inline between queues
    can nest.
24. **Completing on another thread needs nothing new from the protocol.**
    `sync_wait` over a pool's scheduler; `when_all` of four children
    completing concurrently on a pool's threads, 200 times; a stop requested
    from another thread, completing the waiting operation there; and a child
    failing on a pool's thread, stopping its sibling from that thread: all
    pass in every mode, under ThreadSanitizer (GCC, three runs each) as well
    as ASan and UBSan. ThreadSanitizer found one race, in the queue rather
    than the protocol: `finish()` notified after unlocking, so `sync_wait`
    could destroy its loop while a pool's thread was still notifying. Both
    `push()` and `finish()` now notify under the lock.
25. **Result destinations let the adaptors move nothing.** `continues_on`
    has the child construct its payload at the receiver's destination, then
    hops and delivers; only a completion that decays (a reference) is staged
    and copied, as C++26 requires. `bulk` calls `f` on the values where the
    receiver wants them, then delivers them. So an immovable value crosses
    `continues_on`, and `bulk` updates one in place: both checked, and
    neither possible with C++26's adaptors, which store the values in their
    own state and move them out. `into_variant` must stage, since the child
    can't construct into a `variant`'s alternative.
26. **What `continues_on` adds is a few instructions, except in ERASED
    mode.** `hopped` is `scheduled` with the value produced inline and
    delivered through `continues_on`:

    | | EAGER | ERASED | TYPED | VARIANT |
    |---|---|---|---|---|
    | `hopped`: per iteration | 244 / 261 | 296 / 312 | 264 / 281 | 256 / 261 |
    | against `scheduled` | +10 / +6 | +29 / +30 | +13 / +11 | +13 / +6 |
    | Indirect | 1 | 7 | 2 | 1 |

    After the hop, `continues_on` picks the completion that arrived by its
    index (`by_index` in `handle.hpp`); with one possible completion there is
    nothing to erase in TYPED mode, and no extra indirect call.
27. **Completion signatures depend on the environment in three ways here:**
    `schedule` (and `just_unless_stopped`) declare `set_stopped_t()` only
    when the stop token can be stopped; `on` completes on the environment's
    scheduler, so its signatures name that scheduler's type, and it can't be
    connected where the environment has none; and a test leaf completing
    with the environment's scheduler checks that `starts_on` gives its child
    the scheduler it started on.

### A separately compiled callee

28. **A callee in another translation unit costs a few instructions more
    than one behind an optimization barrier, and no more indirect calls.**
    `remote` is `boundary` with the inner `then` in `remote.cpp`, reached
    through entry points that construct its operation in a frame the caller
    provides, start it, and destroy it; the record and its table are the
    same. Built without LTO:

    | | EAGER | ERASED | TYPED | VARIANT | Indirect |
    |---|---|---|---|---|---|
    | `remote` | 83 / 67 | 98 / 80 | 83 / 67 | 83 / 67 | 2 / 4 / 2 / 2 |
    | against `boundary` | +13 / +9 | +13 / +9 | +13 / +9 | +13 / +9 | the same |
    | `remote_checked` | 111 / 93 | 128 / 105 | 121 / 99 | 115 / 93 | 3 / 5 / 4 / 3 |
    | against `boundary_checked` | +12 / +9 | +12 / +9 | +12 / +9 | +12 / +9 | the same |

    The difference is the same in every mode, so the barrier modelled the
    boundary's control flow faithfully. (Reading, not isolated: the extra
    instructions are the calls to `connect` and `destroy`, which the
    same-TU boundary inlines.) The caller declares the operation's size,
    which `remote.cpp` checks; how a caller learns it is the question
    P4223's `function` answers with its frame allocator.

### Why GCC trails Clang in VARIANT mode

With Clang, VARIANT costs no more than EAGER in any scenario; with GCC it
costs 2 to 17 instructions more in eleven of them (the tables above).
Investigated with GCC's `-fopt-info-inline-missed`, Callgrind's
per-function and per-line counts, and the generated code; nothing below
changes the experiment's code.

29. **`both`'s gap is an inlining limit.** In VARIANT mode GCC won't inline
    `run_root` into the scenario: "`--param large-stack-frame-growth` limit
    reached" (the `choice`s and the operation states make the frame
    larger). Raising that limit (with `max-inline-insns-auto`) takes
    VARIANT's `both` from 89 to 74 instructions, 2 more than EAGER, and
    every `when_all` scenario loses 18 to 21 instructions in every mode.
    The other gaps don't move, and `-O3` changes nothing.
30. **GCC never inlines stdexec's `~inplace_stop_source()`,** in any mode:
    "callee refers to comdat-local symbols". That's about 19 instructions of
    every `when_all`, and part of GCC's deficit against Clang that has
    nothing to do with the mode.
31. **The other gaps are values kept in memory.** In `chain4_throwing`, GCC's
    EAGER code and Clang's VARIANT code both reduce the four `then`s to one
    sign check and `add $4`. GCC's VARIANT code keeps all four checks, stores
    each step's value at the next destination, writes each `choice`'s index,
    and reloads each receiver's pointer to its parent from memory: it doesn't
    see through the path a value takes once a `choice` is involved. Keeping
    a `choice`'s alternative as one `void*` instead of a byte array (every
    alternative is at most a pointer) recovers 1 to 4 instructions per
    scenario, so the representation is a small part of it; the rest wasn't
    isolated.

### Completions that go unpredictably

A `choice`'s index is a branch, and in the scenarios above it always goes
the same way. `predict.sh` measures the coin scenarios in `bench.cpp`: a
leaf completes with a value or an error by a coin flipped per run (always
heads, alternating, or pseudo-random), the error is turned back into a
value, and the two paths meet. In the `opaque_` scenarios each path calls a
function the compiler can't see into, so the paths can't be merged into
straight-line code. Nanoseconds per run, GCC / Clang, the best of five runs
of 20 million on a shared 2-core VM (differences under about half a
nanosecond are noise):

| | heads | alternate | random | random − heads |
|---|---|---|---|---|
| `coin_`, EAGER | 1.93 / 1.55 | 1.93 / 1.55 | 1.92 / 1.55 | 0 / 0 |
| `coin_`, TYPED | 4.08 / 4.00 | 4.48 / 5.02 | 9.95 / 10.20 | +5.9 / +6.2 |
| `coin_`, VARIANT | 3.69 / 1.55 | 3.76 / 1.56 | 8.82 / 1.56 | +5.1 / 0 |
| `opaque_`, EAGER | 3.30 / 2.99 | 3.64 / 3.75 | 8.84 / 8.60 | +5.5 / +5.6 |
| `opaque_`, ERASED | 10.72 / 11.57 | 11.06 / 12.27 | 16.85 / 17.47 | +6.1 / +5.9 |
| `opaque_`, TYPED | 4.57 / 5.43 | 6.24 / 6.51 | 11.00 / 10.98 | +6.4 / +5.6 |
| `opaque_`, VARIANT | 3.74 / 2.67 | 4.16 / 4.53 | 9.57 / 8.61 | +5.8 / +5.9 |

32. **Deferring adds no misprediction of its own.** Where the paths can't be
    merged, a random coin costs 5.5 to 6.4 ns in every mode, EAGER
    included: the coin's own branch, mispredicted half the time (Callgrind's
    simulated predictor counts 0.5 conditional mispredictions per run in
    every mode). A `choice`'s index doesn't add one: the compiler threads it
    into the branch that chose it.
33. **Where the paths are small, the visible modes lose the branch
    altogether.** With `coin_`'s tiny paths, EAGER under both compilers and
    VARIANT under Clang turn the whole thing into straight-line code, and a
    random coin costs nothing; TYPED can't, since the paths meet at an
    erased handle, and VARIANT under GCC doesn't (31).
34. **An alternating coin costs little, with no pattern by mode:** 0 to
    1.9 ns more than all heads where the paths can't be merged (VARIANT
    under Clang the most, then TYPED under GCC), against 5.5 to 6.4 for a
    random one. The machine's predictors mostly learn alternation.

## Tail returns (TAIL mode, 2026-12-01)

Robert Leahy has drafted wording for guaranteed tail calls in C++
(`tail_return`, `try_tail_return`, and a `tail_callable` attribute) and
prototyped them in GCC as `[[gnu::tail_callable]]`, `[[gnu::tail_return]]`
and `[[gnu::try_tail_return]]`
([gcc-mirror/gcc@799f83b](https://github.com/gcc-mirror/gcc/commit/799f83bb9d3d03fb834accb279b446443bc50816),
x86-64 only). In that prototype `tail_callable` selects a callee-pops
calling convention and is part of the function type. Robert's claim is that a
tail-returning stdexec is stdexec with tail-return attributes sprinkled
around. If so, tail returns could replace the handle that `start` and the
completions return: the handle exists so that a delivery made from inside
another doesn't nest.

TAIL mode tests that here. It is EAGER with every delivery from inside
another made a guaranteed tail call, and every function that makes one
`tail_callable` (`TH_TR` and `TH_TC` in the source, empty in the other
modes). Against EAGER the one variable is the guarantee; against VARIANT it
is how control reaches the next delivery. Result destinations, the erased
boundary's record and the algorithms' logic are unchanged, and modes 0 to 3
compile to the same instruction counts as before the change (checked with
the compiler below, before and after).

Built with that commit on GCC trunk (`17.0.0 20261128`), configured
`--enable-languages=c,c++ --disable-bootstrap`. Every number in this section
is from that compiler, for every mode, on the same VM, so they differ from
the tables above (GCC 13.3). Clang can't build TAIL mode, and `CMakeLists.txt`
adds it only where the compiler accepts the attributes.

### What it took

35. **Mostly attributes, but not only.** In the library (`algos.hpp`,
    `payload.hpp`, `sched.hpp`, the remote callee) 52 functions are
    `tail_callable` and 76 returns are tail returns, counting the helpers
    TAIL mode added, and 14 branches of `either()` call `pick` where they
    called `later` (the same function outside TAIL mode). Thirteen functions
    had to be rewritten, for the reasons below, each diagnosed by the
    compiler unless noted:
    - *A closure can't make the tail call on a branch.* A closure is a
      parameter or a local, destroyed before the call ("`tail_return` call
      on local object 'f'"). So in TAIL mode `either()`'s branches return
      handles and `either()` makes the tail call to the one chosen; so do
      `repeat_until`'s `connect_then` and its callers. The typed handles
      survive as a library device, naming what to call next, but appear in
      no signature: every delivery returns `no_operation`.
    - *A library function that isn't `tail_callable` can't be tail-called.*
      `just` delivered through `std::apply`; in TAIL mode it indexes its
      tuple itself.
    - *A value can't reach a completion's tail call by reference.* A
      temporary, or a local of the caller, is gone by the time the call is
      made ("temporary", "reference to local"). Originating a completion
      became two steps: `put()` constructs the payload at the destination,
      then `delivered()` tail-calls the completion. That is result
      destinations under another name. The algorithms needed no change for
      this, since their values were already at destinations or in
      operation states; the test leaves that complete with literals did.
    - *A potentially-throwing argument can't be evaluated in a tail call
      from a `noexcept` function.* Connecting the next child (`let_value`,
      `repeat_until`) moved out of the call into a statement before it.
    - *A closure that refers to a local of the caller can't be passed to
      the tail call.* Two branches captured a local by reference
      (`let_value`'s `s`, `connect_then`'s `c`); GCC rejected both ("refers
      to local 's', which is destroyed"), and they now capture by value.
      Under the wording this would compile and be undefined behaviour (see
      "Wording against implementation").
    - *A cycle of `always_inline` functions doesn't compile.*
      `repeat_until`'s restart passes through one function that isn't
      `always_inline` (`run_picked`), as EAGER's passes through a lambda.
      Not a diagnostic from the tail-return checks: GCC's ordinary "inlining
      failed" error, at `-O0` only.

    And one change of type: the erased boundary's resume table and the
    queue's erased handles hold pointers to `tail_callable` functions,
    which in GCC's prototype are a different type with a different calling
    convention.

### What it measured

36. **The stack stays flat at every optimization level.** `repeat_until`
    counting to 10 and to 1000 (`checks.cpp`; no sanitizers, which the
    compiler was built without, so the `-O0` row isn't comparable with the
    one in 8):

    | Build | EAGER | ERASED | TYPED | VARIANT | TAIL |
    |---|---|---|---|---|---|
    | `-O0` | 7,056 B; 783,216 B | 0 B; 0 B | 432 B; 432 B | 0 B; 0 B | 0 B; 0 B |
    | `-O2` | 32 B; 32 B | 0 B; 0 B | 32 B; 32 B | 0 B; 0 B | 0 B; 0 B |

37. **TAIL costs what EAGER costs, and less where an erased handle used to
    come back.** Instructions and indirect branches per run, as `cg.sh`
    reports them (the indirect count includes `bench`'s own call), with
    GCC's default inlining parameters, then with
    `--param large-stack-frame-growth=10000 --param max-inline-insns-auto=1000`
    (see 29):

    | Scenario | EAGER | VARIANT | TAIL | raised: EAGER / VARIANT / TAIL | Indirect: E / V / T |
    |---|---|---|---|---|---|
    | `chain4` | 8 | 8 | 8 | 8 / 8 / 8 | 1 / 1 / 1 |
    | `chain4_throwing` | 34 | 65 | 13 | 13 / 58 / 13 | 1 / 1 / 1 |
    | `let` | 8 | 8 | 8 | 8 / 8 / 8 | 1 / 1 / 1 |
    | `both` | 58 | 60 | 58 | 58 / 60 / 58 | 1 / 1 / 1 |
    | `boundary` | 62 | 62 | 53 | 62 / 62 / 53 | 3 / 3 / 3 |
    | `repeat` (per iteration) | 12.3 | 25 | 12 | 12.3 / 25 / 12 | 0 / 0 / 0 |
    | `chain4_checked` | 37 | 38 | 37 | 37 / 38 / 37 | 1 / 1 / 1 |
    | `both_live` | 135 | 137 | 135 | 123 / 125 / 123 | 1 / 1 / 1 |
    | `both_checked` | 149 | 157 | 149 | 135 / 143 / 135 | 1 / 1 / 1 |
    | `boundary_checked` | 82 | 86 | 75 | 82 / 86 / 75 | 4 / 4 / 4 |
    | `repeat_checked` | 31 | 37 | 31 | 31 / 37 / 31 | 0 / 0 / 0 |
    | `scheduled` (per iteration) | 233 | 236 | 227 | 233 / 236 / 227 | 1 / 1 / 1 |
    | `hopped` (per iteration) | 246 | 247 | 239 | 246 / 247 / 239 | 1 / 1 / 1 |
    | `remote` | 69 | 69 | 59 | 69 / 69 / 59 | 3 / 3 / 3 |
    | `remote_checked` | 88 | 92 | 81 | 88 / 92 / 81 | 4 / 4 / 4 |

    TAIL is never worse than EAGER or VARIANT. With the limits raised it
    equals EAGER except in the six scenarios that cross an erased boundary
    or a queue, where it saves 6 to 10 instructions with the same indirect
    branches. Reading, not isolated: in EAGER an erased handle comes back to
    the driver, which loops to run it; in TAIL the erased function is jumped
    to. With default parameters, `chain4_throwing`'s 34 against 13 is GCC's
    inliner: EAGER's `run_root` isn't inlined ("large-stack-frame-growth
    limit reached"); raised, EAGER is 13 too. (Reading: TAIL's frames are
    smaller because nothing stays live across a delivery.)
38. **TAIL makes the smallest code and compiles as fast as EAGER.**
    `bench.cpp` at `-O2`, `.text` of the object file and compile time (two
    runs):

    | | EAGER | ERASED | TYPED | VARIANT | TAIL |
    |---|---|---|---|---|---|
    | `.text` | 14,834 B | 19,224 B | 16,975 B | 15,571 B | 13,731 B |
    | Compile | 5.9–6.0 s | 6.4–6.6 s | 6.3–6.5 s | 6.9–7.0 s | 6.0–6.1 s |

39. **Unpredictable completions cost in TAIL what they cost in EAGER.**
    `predict.sh` (20,000,000 runs, best of 5): TAIL is within 0.1 ns of
    EAGER in every coin scenario (`coin_random` 9.15 against 9.09 ns,
    `opaque_random` 14.29 against 14.22), and has EAGER's branchless
    `coin_random`. VARIANT under this GCC doesn't (16.88 ns, 0.5 simulated
    mispredictions per run).
40. **No return type is deduced from the chain, so TAIL compiles what
    EAGER can't.** Every delivery returns `no_operation`, fixed by `go()`,
    `either()` and `run_picked()`. So `again()` deduces its own type (the
    `deduced.4` program), and a `then` around a `repeat_until` whose child is
    scheduled compiles and runs (checked with a throw-away program, not
    added to `checks.cpp`), as in the deferred modes (10).

### Wording against implementation

Seen in the GCC prototype's tests and diagnostics, against Robert's wording
draft of 2026-11-30:

- GCC requires the function that contains a tail return to be
  `tail_callable`; the wording requires that only of the callee.
- GCC makes `tail_callable` part of the function type, so a pointer to a
  `tail_callable` function doesn't convert to an ordinary pointer to
  function; the wording's example accepts `handler_t plain = &dispatch;`.
- GCC rejects passing to a tail call a closure that refers to a local of
  the caller. The wording's condition 3d covers only reference parameters
  and `&` arguments, so it would accept that call, and using the closure
  would be undefined behaviour (its note 9).

### What TAIL mode doesn't show

- TAIL's checks ran without ASan and UBSan, which the compiler was built
  without. Every check passes at `-O0` and `-O2`, also under Valgrind's
  Memcheck, which found nothing; Memcheck doesn't see a stack slot reused
  while something still points at it, the hazard of a tail call.
- One compiler, one target (x86-64), one VM.
- Whether generic code can accept a receiver it doesn't know to be
  `tail_callable`. Here every receiver is the library's or the tests', all
  marked. Against an unmarked one, `tail_return` is ill-formed ("callee ...
  is not declared 'tail_callable'"), and `try_tail_return` falls back to an
  ordinary call, without a diagnostic where the failure depends on a
  template argument, so the stack bound would be silently lost. Neither
  the wording nor the prototype offers a way to ask. Not built.

## Reading

- With tail returns (TAIL mode), the continuation half of the protocol no
  longer needs a returned handle: TAIL has the bounded stack handles were
  introduced for, at EAGER's cost and code size, and costs less than any
  handle mode where an erased handle used to come back (36 to 38). What it
  doesn't replace is result destinations; it makes them necessary, since a
  value can't cross a tail call by reference (35). Robert's "sprinkled
  attributes" held for most of the library, but thirteen functions needed
  rewriting, and each kind is something an author of senders would have
  to know.
- The typed handle earns its keep where a delivery has exactly one possible
  outcome, which is most pass-through layers and every function that can't
  throw: there it costs what nesting costs, without relying on the optimizer
  for stack safety. Clang's EAGER loop (8) is a reminder that the optimizer
  can't be relied on.
- Stop tokens cost little where nothing can stop, and where something can,
  the dominant cost is registering callbacks to forward a stop, not asking
  for one. Each stoppable leaf adds a place where outcomes meet, which makes
  how those are handled (erase or choose) more consequential.
- Where outcomes meet, erase or branch is a real choice: erasing keeps the
  types trivial and costs about as much as erasing everything; a `choice`
  costs little and keeps the types small. Robert's explosion came from
  threading every reachable continuation type through every algorithm. What
  prevents it here is merging where outcomes meet, not a cap on the merge:
  a `choice` holds one meeting place's outcomes, which its completion
  signatures bound, and the cap of four never came into play. Its real
  limit is compile time, which grows quickly with width but is negligible at
  the widths these algorithms produce.
- Loops: with a `choice` at the loop's branch they need no indirect
  call, and their stack stays flat without the optimizer's help. That makes
  typed branches (VARIANT) worth more than erased ones (TYPED) twice over: on
  the path through the branch, and around loops.
- Generality is mostly paid in source, not at run time: most of the growth
  is in `when_all` and `let_value`, and in the payload layer every algorithm
  shares.
- The pair `<R, Sig>` maps onto the erased form cleanly. Here the erased form
  is `{function, data}` with one function per `(T, Sig)`, so there is no
  `how` at all; converting to `{record, how}` instead would need every
  receiver's parent to start with a record.

## What it doesn't show

- The timings are from one shared VM with one microarchitecture; code size
  and compile time across the modes are measured once, with one compiler
  (38).
- Completion on other threads is checked, not measured: the counts are for
  a `run_loop` drained on its own thread. Nothing measures contention or
  wall-clock time, and the queue is a plain mutex and condition variable.
- Of the standard's algorithms, these are missing: `split`,
  `bulk_chunked` and `bulk_unchunked`, `when_all_with_variant`,
  `stopped_as_optional` and `stopped_as_error`, `read_env` and `write_env`,
  `affine_on`, and `counting_scope` with `spawn` and `spawn_future`. `bulk`
  ignores its execution policy and calls `f` in order on the completing
  thread. Schedulers can't customize algorithms (no domains), and there is
  no `schedule_from`.
- Only the stop token is forwarded across the erased boundary; no other
  query, and no scheduler affinity.
- No comparison with the `{record, how}` erased layout, which `kv-dest`
  measured, nor with Robert's branch itself (it isn't built here).
