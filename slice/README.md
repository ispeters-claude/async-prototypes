# The slice: the asynchronous calling convention end to end (2026-11-28)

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
"Evidence" are the findings under "Observed"; R1 to R6 are the readings.
"Answered" means the slice has measured something and a reading says what
it means. None of the readings has been ruled on, except where it says so.
A question leaves this list when it has a ruling.

The slice is a lab bench. It keeps every design it compares buildable, the
losing ones included, because they're the evidence. A polished
implementation of the designs that win belongs in a directory of its own,
citing a tagged commit of this one.

### Asked of the slice from the start

| # | Question | Status | Answer | Evidence |
|---|---|---|---|---|
| 1 | Does the design work end to end? | Answered | Yes, on one strand, with hand-lowered bodies. Results never move across a `function`, an immovable value through a filtering middle included. No heap use while the frames fit the strand's first slab. | 1, 2, 4 |
| 2 | Which destination design: 3A, 4A or 5A (W-163)? | Answered | 4A, chained (`CHAIN`). It's within noise of the pointer tables, for one more indirect branch per layer. Resolving once at `start` (`ONCE`) is worse everywhere. Not measured: platforms where indirect calls are dear (CFI, retpolines). | 6 to 9, 25; R1 |
| 3 | Is the frame allocated in `connect` or in `start` (W-161)? | Half answered | `start`, on cost, and callee-pushed frames need it. Whether an allocation failure may become a completion isn't tested. | 10, 13; R2 |
| 4 | TYPED or VARIANT as the merge? | Mostly answered | Behind `function`s they compile to the same code. VARIANT's build time grows much faster than a chain's depth. Binary size isn't measured. | 5, 19; R5 |
| 5 | Does a firewall that erases only handles contain VARIANT's build time? | Answered | Yes, for one indirect branch per crossing. | 19, 20 |
| 6 | What does a call cost against the synchronous call? | Answered: not parity | 1.7 to 2.7 times the instructions (GCC). Per erased layer, 164 to 168 instructions and 4 indirect branches against 59 and 1. | 16, 17, 24; R3 |
| 7 | What does a call cost against C++26 (P4223R2's `function`, `task`)? | Open | Not built. | |
| 8 | Should `just` call a defaulted `set_value`, or construct and then complete? | Open | Not built. | |
| 9 | What does adapting a C++26 sender cost? | Open | Not built. | |
| 10 | What do arguments in place save (W-145)? | Open | Not built. Without them each erased call moves its arguments once more than the synchronous call, about 30 of a layer's 109 extra instructions (GCC). | 3, 18 |
| 11 | How deep does the machine stack get under inline completion? | Open | Not reported. | |
| 12 | Do P4014R2's examples work as bodies (W-151)? | Open | Not built. | |
| 13 | Are the boundary extensions one paper (D4481) or several? | Open | Deferred until the slice existed, and not revisited since. | |

### Found while building it, and answered

| # | Question | Answer | Evidence |
|---|---|---|---|
| 14 | Who pushes the callee's frame? | The callee, and only what it keeps (agreed with Ian). A cache hit pushes nothing. | 4, 12, 13 |
| 15 | Is there one erased entry or two? | One, `submit`, which connects and starts (name agreed with Ian). | 10 |
| 16 | Must the caller call `destroy`? | Not for a body that's dead at completion. | 11 |
| 17 | What does a typed receiver hold, and must its child store it? | One pointer to its parent's operation, and no. | 22 to 24; R6 |
| 18 | Does the receiver's shape change the answer to 2? | No. All four designs gain alike. | 25 |
| 19 | Does the erased receiver need a destination table (`out`)? | Not with 4A. The record and the strand are left. | R6 |

### Found while building it, and open

Most important first.

| # | Question | What's known |
|---|---|---|
| 20 | Where do the other ~80 instructions and 3 indirect branches per erased layer go, and which can be removed? | R3 attributes them to "the protocol itself". Not broken down further. |
| 21 | Does the strand belong in the erased receiver, or behind the record? | R6. |
| 22 | Must a receiver that crosses the erasure fit in two registers? | An inference from one stall in Clang's code, which wasn't counted directly (15; R4). |
| 23 | How would an implementation inline receivers without undefined behaviour? | `container_of` here is formally undefined ("Receivers"). |
| 24 | What do inlined receivers do for long statically composed chains, and to build time? | The bench's only such chain has two levels (25). |
| 25 | Why does crossing a firewall cost GCC about 32 instructions and Clang about 6? | Not established (20). |
| 26 | Is CRTP the right form for the receiver base? | Its static hooks can't take the members' names ("Receivers"). No generated code depends on it. |

### About the bench, not the design

Findings 9 (in part), 14, 15, 17, 18, 22 and 26, and the note on pinning
the stack, explain measurements or correct earlier ones. They're kept
because the numbers above depend on them.

## Files

| File | What |
|---|---|
| `handle.hpp`, `payload.hpp`, `env.hpp`, `algos.hpp`, `sched.hpp` | `typed-handle/`'s protocol and algorithms, with receivers reduced to one pointer that a child needn't store ("Receivers", below) |
| `stack.hpp` | The async stack: a strand of slabs with `push`, `top` and `pop_to`, and `get_frame_allocator` |
| `function.hpp` | The stand-in `function`, its generated entry point, `submit`, the continuation record and the four destination designs; `erase_handles` |
| `kv.hpp` | The bodies, the interfaces they're behind, the root |
| `stores.cpp` | The definitions behind the interfaces (the factories), compiled on their own |
| `sync.hpp` | The synchronous yardstick: the same bodies as plain virtual functions |
| `scenarios.hpp` | The workloads, as one X-macro shared by the checks and the bench |
| `checks.cpp` | Every scenario's outcome, copies and moves, frame storage and heap allocations |
| `bench.cpp`, `cg.sh`, `time.sh` | Instructions and indirect branches under Callgrind; nanoseconds per call |
| `build_time.cpp`, `build_time.sh` | What `erase_handles` does to build time |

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
and `sp` the strand. It invokes the factory, then connects and starts the
sender it returns, in one call. The factory must be stateless and
`noexcept`, and it borrows the curried arguments, which stay in the
caller's `function` until the call has completed.

Connecting an lvalue `function` borrows it. A body does this: the awaited
call's `function` is a temporary that lives to the end of the
full-expression. Connecting an rvalue moves it into the operation. The
root and the statically composed algorithms do this. Connecting does
nothing else: the call happens at `start`.

**The callee decides what outlives the call.** It runs on the machine
stack and pushes on the strand only what it keeps:

- A body that completes before it has to wait pushes nothing: a cache
  hit, a leaf that answers inline.
- A body that waits pushes itself, with what must survive the wait.
- A sender that isn't a hand-lowered body is pushed whole. If its
  operation owns something, it's pushed inside a wrapper that destroys it
  on the way to completing.

This is the settled rule that a handle-aware operation needn't outlive
`start`, and that whatever it keeps, `start` pushes on the async stack.
The caller notes the strand's top before the call and pops back to it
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
The strand isn't in the table: it is passed to the callee, which keeps it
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
(the strand), which is now in the root's state.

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
| `pass_store` | `co_return co_await inner->fetch(std::move(key))`, in chains of 1, 2, 4, 8 and 40 (deeper than the root's 4 KiB of strand) |
| `mem5_store`, `pass5_store` | A leaf with five completions (a value, three typed errors, stopped), under two pass-through layers |
| `pinned_default` | `get_or` for a type whose move constructor is deleted |
| `generic_src` | A `function` whose factory returns a composed sender, `then(just(str), id)`, not a hand-lowered body: its operation owns a string, so it goes through the destroying wrapper |

## Building

`cmake --workflow --preset gcc-debug` builds and runs everything with the
rest of the repository. `ctest -R '^slice\.'` runs just these: the checks
in all 32 configurations (four modes by four destination designs, with
receivers stored or inlined), a short run of every bench scenario, and the
build-time chain at depth 16.

By hand, with `$STDEXEC` stdexec's `include` directory at 30acdb0:

```sh
g++ -std=c++23 -O1 -fsanitize=address,undefined -DSLICE_COUNT -isystem "$STDEXEC" \
  -DTH_MODE=3 -DSLICE_DEST=0 -DTH_INLINE_RECEIVERS=1 checks.cpp stores.cpp -o checks && ./checks
./cg.sh g++ 1000; ./cg.sh clang++ 1000      # STDEXEC defaults to a preset's copy
CONFIGS="3:0:0 3:0:1" ./cg.sh g++ 1000       # TH_MODE:SLICE_DEST:TH_INLINE_RECEIVERS
./time.sh g++ 500000; ./build_time.sh g++
```

Measured with GCC 13.3 and Clang 18.1, libstdc++, at `-O2 -DNDEBUG`,
statically linked, on x86-64. The callees are in their own translation
unit, built without LTO. In the `gcc-debug` preset the checks run under
ASan and UBSan, and all 37 tests pass. Clang ran the checks in TYPED and
VARIANT, receivers stored and inlined, without sanitizers, because the
sandbox lacks their runtimes. Both compilers build everything with
`-Wall -Wextra -Wpedantic` and no warnings.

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

Each asynchronous call includes its root. `run_slice` puts a strand on the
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
   the strand empty.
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
   the root's 4 KiB strand: 0 `operator new` calls and 0 slabs, except in
   `pass40_value`, which needs 5,120 B and allocates one slab per call.
   Slabs are freed when they empty, and not cached. Frame storage, the
   strand's high-water mark:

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
    (its strand moved into its state), which is the likely source; that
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
   strand. `OUT` needs a third word.
5. **VARIANT against TYPED is a question about composed code, and the
   firewall answers its build-time objection.** Behind `function`s the
   modes are the same. In composed code, VARIANT's build time is the
   cost, and `erase_handles` contains it for one indirect call per
   crossing. TYPED offers no such trade: it erases at every merge.
6. **Inlined receivers are worth having, and decide nothing between the
   designs.** They take 6% out of every waiting frame and 2 to 5
   instructions out of every layer, in all four designs alike, so 1 (4A)
   stands. With 4A, `fn_receiver` needs no `out`, which leaves the record
   and the strand: the two-word receiver 4 asks for. Whether the strand
   belongs in the receiver or behind the record is still open.

## What it doesn't show

- The C++26 baselines in the same binary: P4223R2's `function` and
  `task`, which need stdexec 5afe072. `kv-handle/`'s numbers are from
  another binary and other bodies.
- One C++26 sender inside the slice through the generic adaptor, and
  `just` calling a defaulted `set_value` (the roadmap's other two
  variables).
- A compiler. Every body is lowered by hand, and says itself that it's
  dead at completion.
- Concurrency: one strand; no forks, no completion on another thread, no
  cancellation crossing a `function` (the stop token is forwarded, and
  `five_stopped` only produces stopped).
- Allocation failure, and a strand that keeps a slab rather than
  allocating one per deep call.
- Code size of the bodies, MSVC, other architectures, CFI or retpolines,
  and a machine that isn't a shared VM.
- The P4014 acceptance suite (W-151).
- Inlined receivers in long statically composed chains, and their effect
  on build time.
