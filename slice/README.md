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

## Files

| File | What |
|---|---|
| `handle.hpp`, `payload.hpp`, `env.hpp`, `algos.hpp`, `sched.hpp` | `typed-handle/`'s protocol and algorithms, unchanged |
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
in all 16 configurations (four modes by four destination designs), a short
run of every bench scenario, and the build-time chain at depth 16.

By hand, with `$STDEXEC` stdexec's `include` directory at 30acdb0:

```sh
g++ -std=c++23 -O1 -fsanitize=address,undefined -DSLICE_COUNT -isystem "$STDEXEC" \
  -DTH_MODE=3 -DSLICE_DEST=0 checks.cpp stores.cpp -o checks && ./checks
./cg.sh g++ 1000; ./cg.sh clang++ 1000      # STDEXEC defaults to a preset's copy
./time.sh g++ 500000; ./build_time.sh g++
```

Measured with GCC 13.3 and Clang 18.1, libstdc++, at `-O2 -DNDEBUG`,
statically linked, on x86-64. The callees are in their own translation
unit, built without LTO. In the `gcc-debug` preset the checks run under
ASan and UBSan, and all 21 tests pass. Clang ran the checks in TYPED and
VARIANT without sanitizers, because the sandbox lacks their runtimes. Both compilers build everything with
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
   measured) and in build time (17 below).

### Destinations: W-163

VARIANT:

| Scenario | Sync | CHAIN | ONCE | RECORD | OUT |
|---|---|---|---|---|---|
| `get_hit` | 225/4 (205/4) | 384/7 (396/9) | 386/7 (397/9) | 383/6 (390/8) | 380/6 (393/8) |
| `get_miss` | 352/6 (296/6) | 668/13 (724/16) | 671/13 (726/16) | 655/10 (685/13) | 654/10 (690/13) |
| `get_or_value` | 308/5 (295/7) | 634/11 (713/17) | 645/11 (721/17) | 645/9 (710/15) | 636/9 (715/15) |
| `get_or_error` | 234/3 (225/5) | 589/9 (674/16) | 604/10 (685/17) | 598/7 (670/14) | 589/7 (675/14) |
| `or_else_error` | – | 331/5 (456/10) | 335/5 (458/10) | 328/4 (452/9) | 330/4 (457/9) |
| `tier_secondary` | 455/9 (438/10) | 834/18 (982/23) | 863/20 (1006/25) | 828/15 (979/20) | 836/15 (989/20) |
| `tier_get_secondary` | 456/9 (442/10) | 869/20 (1010/25) | 877/20 (1018/25) | 856/16 (945/21) | 854/16 (957/21) |
| `pass1_value` | 265/5 (259/6) | 541/11 (634/15) | 557/12 (648/16) | 537/9 (632/13) | 544/9 (639/13) |
| `pass2_value` | 324/6 (320/8) | 709/15 (855/21) | 738/17 (881/23) | 705/12 (855/18) | 717/12 (864/18) |
| `pass4_value` | 442/8 (442/12) | 1045/23 (1297/33) | 1100/27 (1347/37) | 1041/18 (1301/28) | 1063/18 (1314/28) |
| `pass8_value` | 678/12 (686/20) | 1717/39 (2181/57) | 1824/47 (2279/65) | 1713/30 (2193/48) | 1755/30 (2214/48) |
| `pass8_error` | 595/10 (608/18) | 1633/37 (2101/55) | 1740/45 (2199/63) | 1629/28 (2113/46) | 1671/28 (2134/46) |
| `five_value` | – | 713/15 (829/21) | 777/21 (885/27) | 723/12 (839/18) | 732/12 (846/18) |
| `five_timeout` | – | 714/14 (773/20) | 778/20 (829/26) | 732/11 (784/17) | 735/11 (791/17) |
| `pinned_error` | – | 388/7 (445/12) | 403/8 (457/13) | 377/5 (429/10) | 376/5 (433/10) |
| `generic_then` | – | 280/4 (264/8) | 283/4 (264/8) | 277/3 (259/7) | 281/3 (264/7) |

Nanoseconds per call (GCC / Clang), the best of seven runs of 500,000, on
a shared two-core VM, so differences under about 10% aren't findings.
Clang's column is the better of two runs:

| Scenario | Sync | CHAIN | ONCE | RECORD | OUT |
|---|---|---|---|---|---|
| `get_hit` | 15 / 14 | 28 / 29 | 29 / 28 | 31 / 30 | 38 / 32 |
| `get_miss` | 25 / 19 | 49 / 52 | 47 / 50 | 49 / 49 | 50 / 61 |
| `get_or_error` | 19 / 24 | 48 / 50 | 48 / 52 | 54 / 50 | 48 / 56 |
| `tier_secondary` | 35 / 49 | 73 / 83 | 73 / 84 | 78 / 83 | 70 / 92 |
| `pass1_value` | 18 / 27 | 42 / 41 | 42 / 42 | 40 / 42 | 42 / 51 |
| `pass8_value` | 41 / 46 | 150 / 149 | 149 / 159 | 138 / 154 | 147 / 189 |
| `five_value` | – / – | 57 / 55 | 56 / 60 | 57 / 55 | 56 / 63 |

6. **4A as `kv-dest` built it (CHAIN) is within noise of the pointer
   tables.** Its instructions are between 5% fewer and 3% more than
   `RECORD`'s and `OUT`'s in every scenario with GCC, and between 4% fewer
   and 7% more with Clang (the 7% is `tier_get_secondary`, 1,010 against
   `RECORD`'s 945). In `pass8_value` it costs 1,717 against 1,713 and 1,755
   with GCC, and 2,181 against 2,193 and 2,214 with Clang. It costs one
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
   With five completions they cost 10 to 19 instructions more than `CHAIN`
   (`five_value`), and they save one indirect branch per call. In
   instructions, `OUT` and `RECORD` are indistinguishable.
9. **Clang's `OUT` is slower than its instruction count says.** In both
   timing runs it took about 25% longer than the other designs at depth 8
   (189 to 192 ns against about 150), and longer on `get_miss` and
   `tier_secondary` too, though its instructions are within 2% of
   `CHAIN`'s. GCC's `OUT` shows nothing similar. Not investigated:
   Callgrind counts nothing that would explain it.

### How the frames got here, and W-161

The slice started with the caller pushing the callee's whole operation, at
`connect` or at `start` (`SLICE_ALLOC`, for W-161). It then went through two
changes, measured one at a time. VARIANT, `CHAIN`:

| Scenario | Whole operation, pushed at `connect` | … at `start` | … without `destroy` (b) | Callee pushes what it keeps (c) |
|---|---|---|---|---|
| `get_hit` | 436/9 (445/11) | 431/8 (422/10) | 416/7 (408/9) | 384/7 (396/9) |
| `get_miss` | 729/16 (757/19) | 719/14 (731/17) | 704/13 (717/16) | 668/13 (724/16) |
| `get_or_error` | 671/12 (733/19) | 663/10 (686/17) | 648/9 (672/16) | 589/9 (674/16) |
| `tier_secondary` | 966/22 (1092/27) | 953/19 (1021/24) | 934/18 (1002/23) | 834/18 (982/23) |
| `pass1_value` | 633/14 (702/18) | 623/12 (657/16) | 608/11 (643/15) | 541/11 (634/15) |
| `pass8_value` | 2173/56 (2564/74) | 2121/47 (2379/65) | 2001/39 (2267/57) | 1717/39 (2181/57) |
| `five_value` | 849/20 (957/26) | 838/17 (894/23) | 808/15 (866/21) | 713/15 (829/21) |
| `pinned_error` | 474/10 (542/15) | 467/8 (497/13) | 452/7 (483/12) | 388/7 (445/12) |

10. **Allocating at `start` saved one indirect call per erased call,**
    while the caller still pushed the whole operation. `connect` and
    `start` folded into one entry, saving 3 to 8 instructions per call with
    GCC and 20 to 24 with Clang. No allocation fails here, so nothing
    measured an allocation failure becoming a completion.
11. **Skipping `destroy` for bodies dead at completion (b) saved about 15
    instructions and one indirect branch per call into a body.** A body's
    type has a non-trivial destructor, but at completion nothing in it is
    alive.
12. **Callee-pushed frames (c) saved GCC another 14% at depth 8 and Clang
    4%.** The push and pop vanish for paths that keep nothing, and so does
    the size the caller read from the descriptor. The indirect branches
    didn't change, since b already made one entry call and no `destroy`.
    With Clang, `get_miss` and `get_or_error` got slightly dearer (7 and
    2 instructions).
13. **Callee-pushed frames make W-161's answer structural.** The callee
    can push only what it keeps if `connect` does nothing and `start`
    makes the call. Allocating at `connect` would need the whole operation
    pushed by the caller, and a `destroy` for an operation never started.
    So `SLICE_ALLOC` is gone.

### Against the synchronous call

14. **The asynchronous calls cost 1.7 to 2.7 times the synchronous ones'
    instructions with GCC (1.9 to 3.5 with Clang), and 1.9 to 3.7 times
    their time.** Per erased pass-through layer (`pass8_value` less
    `pass1_value`, over 7), GCC spends 168 instructions and 4 indirect
    branches against the synchronous 59 and 1. Clang spends 221 and 6
    against 61 and 2.
15. **GCC's four indirect branches per layer are the protocol's.** They are
    the virtual call (which the synchronous call makes too), `submit`,
    `CHAIN`'s destination lookup, and the resume function. Clang makes two
    more per layer. Not investigated.
16. **The argument's extra cost is real but smaller than first reported.**
    Each erased call moves its key one more time than the synchronous call
    (3 above). Attributing Callgrind's counts to source lines, which is
    only approximate under inlining, puts about 63 instructions per layer
    in `std::string` against 32 synchronously, so about 30 of the 109
    extra. The first version of this README put "about half" of each
    layer in the argument. That came from a per-function breakdown of the
    first design, which counted every string operation, the one the
    synchronous call also makes included.

### Build time and `erase_handles`

`build_time.cpp`: a chain of `then`s whose functions may throw, so every
level is a place where two outcomes meet, with an `erase_handles` every 8
or 4 levels. Seconds to compile and link at `-O2` (one run each),
instructions and indirect branches per run:

| Mode | Depth | No firewall | Every 8 | Every 4 |
|---|---|---|---|---|
| TYPED, GCC | 32 | 2.1 s; 958/31 | 1.8 s; 1021/36 | 1.9 s; 1065/40 |
| TYPED, GCC | 64 | 5.7 s; 1903/63 | 3.1 s; 2012/72 | 3.4 s; 2100/80 |
| VARIANT, GCC | 16 | 1.7 s; 176/0 | 1.5 s; 249/2 | 1.2 s; 301/4 |
| VARIANT, GCC | 32 | 6.1 s; 329/0 | 1.9 s; 456/4 | 1.8 s; 560/8 |
| VARIANT, GCC | 64 | 73.9 s; 672/0 | 4.7 s; 867/8 | 3.9 s; 1077/16 |
| TYPED, Clang | 64 | 6.8 s; 1347/64 | 5.0 s; 1430/72 | 5.5 s; 1504/80 |
| VARIANT, Clang | 32 | 5.9 s; 623/0 | 2.5 s; 648/4 | 2.5 s; 664/8 |
| VARIANT, Clang | 64 | 41.7 s; 1263/0 | 6.6 s; 1300/8 | 6.6 s; 1326/16 |

At depth 8 every point takes about 1 s. The full table is
`build_time.sh`'s output.

17. **VARIANT's build time grows much faster than its depth. A firewall
    every 8 levels brings it back to TYPED's or below.** Without one, a
    VARIANT chain takes 1.0, 1.7, 6.1 and 74 s at depths 8, 16, 32 and 64
    with GCC (1.1, 1.8, 5.9, 42 with Clang). TYPED takes 1.1 to 5.7 s
    (1.0 to 6.8). With `erase_handles` every 8 levels, VARIANT at depth
    64 takes 4.7 s with GCC and 6.6 s with Clang.
18. **The firewall costs one indirect branch per crossing.** It also
    costs some instructions: 29% with GCC (672 to 867 at depth 64), 3%
    with Clang (1,263 to 1,300). Even so, it stays well below TYPED,
    which makes an indirect call at every level (1,903/63 and
    1,347/64). A firewall every 4 levels saves little more build time
    than one every 8, and costs more instructions.

### The workload that doesn't apply

19. **The entry's signature is fixed, whatever the function's arity.**
    The hand-off's "one more parameter than `get_or`" workload tested
    register pressure in an entry that took the arguments themselves.
    Here the curried arguments reach the callee through the `function`,
    as one pointer to their tuple. `submit` takes four arguments, five in
    `OUT`.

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
   instructions more than a synchronous call with GCC (160 with Clang).
   About 30 of those are the argument's second move and dead strings
   (W-145, arguments in place across the interface, is the question
   there). The rest is the protocol itself: the entry call, the
   destination lookup, the resume function, and the handle passing
   between them.
4. **VARIANT against TYPED is a question about composed code, and the
   firewall answers its build-time objection.** Behind `function`s the
   modes are the same. In composed code, VARIANT's build time is the
   cost, and `erase_handles` contains it for one indirect call per
   crossing. TYPED offers no such trade: it erases at every merge.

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
